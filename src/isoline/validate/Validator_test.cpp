// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/binary/testing/OpcodeRowModules.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/validate/ValidationError.hpp>
#include <isoline/validate/Validator.hpp>
#include <isoline/validate/testing/BranchBodies.hpp>

using isoline::Feature;
using isoline::FeatureSet;
using isoline::binary::DecodeErrorCode;
using isoline::binary::DecodeLimits;
using isoline::binary::decodeModule;
using isoline::binary::ExternKind;
using isoline::binary::F32;
using isoline::binary::FuncRef;
using isoline::binary::FuncType;
using isoline::binary::GlobalType;
using isoline::binary::I32;
using isoline::binary::I64;
using isoline::binary::Limits;
using isoline::binary::MemoryType;
using isoline::binary::Mutability;
using isoline::binary::TableType;
using isoline::binary::testing::encodeU32;
using isoline::binary::testing::ModuleBuilder;
using isoline::validate::FrameShape;
using isoline::validate::ModuleShape;
using isoline::validate::NoFunction;
using isoline::validate::NoInstruction;
using isoline::validate::specMessage;
using isoline::validate::validateModule;
using isoline::validate::ValidationError;
using isoline::validate::ValidationErrorCode;

namespace
{

/// Limits of at least @p min, unbounded.
Limits atLeast(uint64_t min)
{
    return Limits { .min = min, .max = std::nullopt, .addressType = isoline::binary::AddressType::I32 };
}

/// Limits from @p min to @p max.
Limits between(uint64_t min, uint64_t max)
{
    return Limits { .min = min, .max = max, .addressType = isoline::binary::AddressType::I32 };
}

/// Decodes and validates @p builder's module under @p limits; fails the test when it does not decode.
std::expected<ModuleShape, ValidationError> validated(ModuleBuilder const& builder,
                                                      FeatureSet const& features = FeatureSet::wasm2(),
                                                      DecodeLimits const& limits = {})
{
    auto const bytes = builder.build();
    auto const module = decodeModule(bytes, features, limits);
    if (!module)
        UNSCOPED_INFO("decode error " << static_cast<int>(module.error().code) << " at "
                                      << module.error().offset);
    REQUIRE(module.has_value());
    return validateModule(*module, features, limits);
}

/// The error validating @p builder's module reports, or nullopt when it is valid.
std::optional<ValidationErrorCode> errorOf(ModuleBuilder const& builder,
                                           FeatureSet const& features = FeatureSet::wasm2())
{
    auto const result = validated(builder, features);
    if (result)
        return std::nullopt;
    return result.error().code;
}

/// A module of one function of type @p type, with @p locals, whose body is @p body.
ModuleBuilder functionOf(FuncType const& type,
                         std::vector<uint8_t> body,
                         std::vector<isoline::binary::ValueType> locals = {})
{
    auto builder = ModuleBuilder {};
    builder.type(type).function(0, std::move(locals), std::move(body));
    return builder;
}

/// A module of one function [] -> [] whose body is @p body.
ModuleBuilder voidFunctionOf(std::vector<uint8_t> body)
{
    return functionOf(FuncType {}, std::move(body));
}

/// A module of one function [] -> [i32] whose body is @p body.
ModuleBuilder i32FunctionOf(std::vector<uint8_t> body)
{
    return functionOf(FuncType { .params = {}, .results = { I32 } }, std::move(body));
}

} // namespace

TEST_CASE("Validator.acceptsAdd")
{
    auto const builder =
        functionOf(FuncType { .params = { I32, I32 }, .results = { I32 } }, { 0x20, 0x00, 0x20, 0x01, 0x6A });
    CHECK(validated(builder).has_value());
}

TEST_CASE("Validator.typeMismatch")
{
    auto const result = validated(i32FunctionOf({ 0x42, 0x00 }));
    REQUIRE_FALSE(result.has_value());
    // Found at the final end, where the body's results are popped.
    CHECK(result.error() == ValidationError { ValidationErrorCode::TypeMismatch, 0, 1 });
    // An operand of the wrong type, and one missing.
    CHECK(errorOf(i32FunctionOf({ 0x42, 0x00, 0x41, 0x00, 0x6A })) == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(i32FunctionOf({ 0x41, 0x00, 0x6A })) == ValidationErrorCode::TypeMismatch);
    // A value left over.
    CHECK(errorOf(voidFunctionOf({ 0x41, 0x00 })) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.wideNeedsTwoResults")
{
    auto const features = FeatureSet::wasm3().with(Feature::WideArithmetic);
    auto const mulWideU = std::vector<uint8_t> { 0x20, 0x00, 0x20, 0x01, 0xFC, 0x16 };
    auto const add128 = std::vector<uint8_t> { 0x20, 0x00, 0x20, 0x01, 0x20, 0x00, 0x20, 0x01, 0xFC, 0x13 };
    CHECK(errorOf(functionOf(FuncType { .params = { I64, I64 }, .results = { I64 } }, mulWideU), features)
          == ValidationErrorCode::TypeMismatch);
    CHECK(
        errorOf(functionOf(FuncType { .params = { I64, I64 }, .results = { I64, I64 } }, mulWideU), features)
        == std::nullopt);
    CHECK(errorOf(functionOf(FuncType { .params = { I64, I64 }, .results = { I64, I64 } }, add128), features)
          == std::nullopt);
    // Three operands are one too few.
    CHECK(errorOf(functionOf(FuncType { .params = { I64, I64 }, .results = { I64, I64 } },
                             { 0x20, 0x00, 0x20, 0x01, 0x20, 0x00, 0xFC, 0x13 }),
                  features)
          == ValidationErrorCode::TypeMismatch);
    // An i32 operand is not an i64.
    CHECK(
        errorOf(functionOf(FuncType { .params = { I64, I32 }, .results = { I64, I64 } }, mulWideU), features)
        == ValidationErrorCode::TypeMismatch);
    // Without the proposal the instruction does not decode.
    auto const bytes =
        functionOf(FuncType { .params = { I64, I64 }, .results = { I64, I64 } }, mulWideU).build();
    auto const decoded = decodeModule(bytes, FeatureSet::wasm3());
    REQUIRE_FALSE(decoded.has_value());
    CHECK(decoded.error().code == DecodeErrorCode::IllegalOpcode);
    CHECK(decoded.error().disabled == Feature::WideArithmetic);
}

TEST_CASE("Validator.unreachablePolymorphic")
{
    CHECK(errorOf(i32FunctionOf({ 0x00, 0x6A })) == std::nullopt);
    // The polymorphic stack still types what is pushed onto it.
    CHECK(errorOf(i32FunctionOf({ 0x00, 0x42, 0x00, 0x6A })) == ValidationErrorCode::TypeMismatch);
    // After br and return the rest of the block is unreachable too.
    CHECK(errorOf(i32FunctionOf({ 0x41, 0x00, 0x0C, 0x00, 0x6A })) == std::nullopt);
    CHECK(errorOf(i32FunctionOf({ 0x41, 0x00, 0x0F, 0x1A, 0x1A })) == std::nullopt);
    CHECK(errorOf(i32FunctionOf({ 0x0F })) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.unknownLocal")
{
    auto const result = validated(functionOf(FuncType {}, { 0x20, 0x05, 0x1A }, { I32 }));
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == ValidationError { ValidationErrorCode::UnknownLocal, 0, 0, 5 });
}

TEST_CASE("Validator.locals")
{
    // (i32) -> (i64) with locals f32 i64 i64: index 0 the param, 1 the f32, 2 and 3 the i64s.
    auto const type = FuncType { .params = { I32 }, .results = { I64 } };
    auto const locals = std::vector { F32, I64, I64 };
    CHECK(errorOf(functionOf(type, { 0x20, 0x03 }, locals)) == std::nullopt);
    CHECK(errorOf(functionOf(type, { 0x20, 0x02 }, locals)) == std::nullopt);
    CHECK(errorOf(functionOf(type, { 0x20, 0x01 }, locals)) == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(functionOf(type, { 0x20, 0x04 }, locals)) == ValidationErrorCode::UnknownLocal);
    // local.set pops, local.tee pops and pushes.
    CHECK(errorOf(functionOf(type, { 0x20, 0x00, 0x21, 0x00, 0x20, 0x02 }, locals)) == std::nullopt);
    CHECK(errorOf(functionOf(type, { 0x42, 0x00, 0x22, 0x03 }, locals)) == std::nullopt);
    CHECK(errorOf(functionOf(type, { 0x42, 0x00, 0x21, 0x00, 0x20, 0x02 }, locals))
          == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.brTableArity")
{
    // block (result i32) block i32.const 0 br_table 0 1 end i32.const 0 end drop: label 0 carries
    // nothing, label 1 (the default) an i32.
    auto const result = validated(voidFunctionOf(
        { 0x02, 0x7F, 0x02, 0x40, 0x41, 0x00, 0x0E, 0x01, 0x00, 0x01, 0x0B, 0x41, 0x00, 0x0B, 0x1A }));
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == ValidationError { ValidationErrorCode::TypeMismatch, 0, 3 });
    // Labels of one arity: block (result i32) i32.const 1 i32.const 0 br_table 0 0 end drop.
    CHECK(errorOf(voidFunctionOf({ 0x02, 0x7F, 0x41, 0x01, 0x41, 0x00, 0x0E, 0x01, 0x00, 0x00, 0x0B, 0x1A }))
          == std::nullopt);
    // A label past the outermost frame.
    CHECK(errorOf(voidFunctionOf({ 0x41, 0x00, 0x0E, 0x01, 0x00, 0x01 }))
          == ValidationErrorCode::UnknownLabel);
}

TEST_CASE("Validator.controlFrames")
{
    CHECK(errorOf(voidFunctionOf({ 0x0C, 0x01 })) == ValidationErrorCode::UnknownLabel);
    // br_if looks its label up before popping its condition, as the reference interpreter does.
    CHECK(errorOf(voidFunctionOf({ 0x0D, 0x05 })) == ValidationErrorCode::UnknownLabel);
    // A loop's label carries its params, not its results: br 0 inside loop (result i32) takes nothing.
    CHECK(errorOf(voidFunctionOf({ 0x03, 0x7F, 0x0C, 0x00, 0x0B, 0x1A })) == std::nullopt);
    // br_if keeps its label's values on the stack.
    CHECK(errorOf(voidFunctionOf({ 0x02, 0x7F, 0x41, 0x01, 0x41, 0x00, 0x0D, 0x00, 0x0B, 0x1A }))
          == std::nullopt);
    // if (result i32) without else cannot produce its result.
    CHECK(errorOf(voidFunctionOf({ 0x41, 0x00, 0x04, 0x7F, 0x41, 0x01, 0x0B, 0x1A }))
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(voidFunctionOf({ 0x41, 0x00, 0x04, 0x7F, 0x41, 0x01, 0x05, 0x41, 0x02, 0x0B, 0x1A }))
          == std::nullopt);
    // Each branch of an if must leave exactly its results.
    CHECK(errorOf(voidFunctionOf({ 0x41, 0x00, 0x04, 0x7F, 0x41, 0x01, 0x05, 0x42, 0x02, 0x0B, 0x1A }))
          == ValidationErrorCode::TypeMismatch);
    // A block type by index: (i32) -> (i32) takes its param from the enclosing stack.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = { I32 }, .results = { I32 } })
        .function(0, {}, { 0x41, 0x05, 0x02, 0x01, 0x41, 0x01, 0x6A, 0x0B, 0x1A });
    CHECK(errorOf(builder) == std::nullopt);
}

TEST_CASE("Validator.unreachableSelect")
{
    // Both operands Unknown: the result is Unknown, which matches any type.
    CHECK(errorOf(i32FunctionOf({ 0x00, 0x1B })) == std::nullopt);
    CHECK(errorOf(voidFunctionOf({ 0x00, 0x1B, 0x1A })) == std::nullopt);
    // One operand known: the result takes its type, so an i64 select cannot end an [] -> [i32] body.
    CHECK(errorOf(i32FunctionOf({ 0x00, 0x42, 0x00, 0x41, 0x00, 0x1B }))
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(i32FunctionOf({ 0x00, 0x41, 0x05, 0x41, 0x00, 0x1B })) == std::nullopt);
    // Untyped select on a reference stays invalid in unreachable code: once as the condition, once as an
    // operand beside an Unknown one.
    CHECK(errorOf(voidFunctionOf({ 0x00, 0xD0, 0x70, 0x1B, 0x1A })) == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(voidFunctionOf({ 0x00, 0xD0, 0x70, 0x41, 0x00, 0x1B, 0x1A }))
          == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.brTableTargetTypes")
{
    // block (result i32) block (result i64) <operands> br_table 0 1 end drop i32.const 0 end drop: both
    // labels carry one value, of different types.
    auto const nested = [](std::vector<uint8_t> const& operands) {
        auto body = std::vector<uint8_t> { 0x02, 0x7F, 0x02, 0x7E };
        body.insert(body.end(), operands.begin(), operands.end());
        body.insert(body.end(), { 0x0E, 0x01, 0x00, 0x01, 0x0B, 0x1A, 0x41, 0x00, 0x0B, 0x1A });
        return voidFunctionOf(std::move(body));
    };
    // Reachable, an i32 operand does not suit label 0's i64.
    CHECK(errorOf(nested({ 0x41, 0x01, 0x41, 0x00 })) == ValidationErrorCode::TypeMismatch);
    // After unreachable the operand is Unknown, which suits both: the spec algorithm (and the interpreter's
    // peek of an Unknown stack) accepts targets of equal arity whatever their types.
    CHECK(errorOf(nested({ 0x00 })) == std::nullopt);
    // An Unknown condition with a known operand still checks the operand against every target.
    CHECK(errorOf(nested({ 0x00, 0x41, 0x01, 0x41, 0x00 })) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.multiValueBlock")
{
    // Type 1 is [] -> [i32 i64]; the body is block (type 1) <inner> end drop drop.
    auto const blockOf = [](std::vector<uint8_t> const& inner) {
        auto body = std::vector<uint8_t> { 0x02, 0x01 };
        body.insert(body.end(), inner.begin(), inner.end());
        body.insert(body.end(), { 0x0B, 0x1A, 0x1A });
        auto builder = ModuleBuilder {};
        builder.type(FuncType {})
            .type(FuncType { .params = {}, .results = { I32, I64 } })
            .function(0, {}, std::move(body));
        return builder;
    };
    CHECK(errorOf(blockOf({ 0x41, 0x01, 0x42, 0x02 })) == std::nullopt);
    CHECK(errorOf(blockOf({ 0x41, 0x01, 0x42, 0x02, 0x0C, 0x00 })) == std::nullopt);
    CHECK(errorOf(blockOf({ 0x42, 0x02, 0x41, 0x01 })) == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(blockOf({ 0x42, 0x02, 0x41, 0x01, 0x0C, 0x00 })) == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(blockOf({ 0x41, 0x01, 0x0C, 0x00 })) == ValidationErrorCode::TypeMismatch);
    // br 0 with nothing on the stack cannot supply the block's two results.
    CHECK(errorOf(blockOf({ 0x0C, 0x00 })) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.elseResetsReachability")
{
    // i32.const 0 if (result i32) unreachable else <branch> end drop: the then-branch is unreachable,
    // the else-branch is typed from a reachable, empty stack again.
    auto const ifOf = [](std::vector<uint8_t> const& elseBranch) {
        auto body = std::vector<uint8_t> { 0x41, 0x00, 0x04, 0x7F, 0x00, 0x05 };
        body.insert(body.end(), elseBranch.begin(), elseBranch.end());
        body.insert(body.end(), { 0x0B, 0x1A });
        return voidFunctionOf(std::move(body));
    };
    CHECK(errorOf(ifOf({ 0x41, 0x01 })) == std::nullopt);
    CHECK(errorOf(ifOf({ 0x42, 0x01 })) == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(ifOf({})) == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(ifOf({ 0x6A })) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.frameShape")
{
    // (block (block i32.const 1 i32.const 2 drop drop)): two operands at most, two labels below the
    // function's own.
    auto const nestedPushes =
        voidFunctionOf({ 0x02, 0x40, 0x02, 0x40, 0x41, 0x01, 0x41, 0x02, 0x1A, 0x1A, 0x0B, 0x0B });
    auto const shape = validated(nestedPushes, FeatureSet::wasm3());
    REQUIRE(shape.has_value());
    REQUIRE(shape->functions.size() == 1);
    CHECK(shape->functions.at(0) == FrameShape { .maxOperands = 2, .maxLabels = 2 });
}

TEST_CASE("Validator.frameShapePerFunction")
{
    // One shape per code entry, in order; an empty body has none of either, and the Unknown operands
    // of unreachable code count like any other.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .function(0, {}, {})
        .function(0, {}, { 0x00, 0x1A, 0x1A, 0x1A }) // unreachable drop drop drop: pops, pushes nothing
        .function(0, {}, { 0x00, 0x41, 0x01, 0x41, 0x02, 0x41, 0x03, 0x1A, 0x1A, 0x1A });
    auto const shape = validated(builder, FeatureSet::wasm3());
    REQUIRE(shape.has_value());
    CHECK(shape->functions
          == std::vector<FrameShape> {
              FrameShape {}, FrameShape {}, FrameShape { .maxOperands = 3, .maxLabels = 0 } });
}

TEST_CASE("Validator.frameShapeOfDeepNesting")
{
    // 100'000 nested blocks: the depth is recorded without recursing.
    constexpr auto Depth = 100'000;
    auto body = std::vector<uint8_t> {};
    body.reserve(std::size_t { 3 } * Depth);
    for ([[maybe_unused]] auto const level: std::views::iota(0, Depth))
        body.insert(body.end(), { 0x02, 0x40 });
    body.insert(body.end(), Depth, 0x0B);
    auto const shape = validated(voidFunctionOf(std::move(body)), FeatureSet::wasm3());
    REQUIRE(shape.has_value());
    CHECK(shape->functions.at(0) == FrameShape { .maxOperands = 0, .maxLabels = Depth });
}

TEST_CASE("Validator.frameShapeCountsRestoredUnknowns")
{
    // unreachable br_if 0 to the function's label of [i32 i32]: br_if takes its operands from the
    // polymorphic stack, Unknowns, and leaves the label's i32 i32 in their place, and those are the
    // body's only operands.
    auto const restored =
        functionOf(FuncType { .params = {}, .results = { I32, I32 } }, { 0x00, 0x0D, 0x00 });
    auto const shape = validated(restored, FeatureSet::wasm3());
    REQUIRE(shape.has_value());
    CHECK(shape->functions.at(0) == FrameShape { .maxOperands = 2, .maxLabels = 0 });

    // block (type 1) <5 x i32.const 0> block unreachable i32.const 0 <branch> end <5 x drop> unreachable
    // end <8 x drop>, type 1 being [] -> [i32 x 8]: the branch to the outer label is checked above the
    // inner block's floor of 5, where the unreachable frame supplies its 8 operands, so the stack reaches
    // 13.
    auto const raisedFloor = [](std::vector<uint8_t> const& branch) {
        auto body = std::vector<uint8_t> { 0x02, 0x01 };
        for ([[maybe_unused]] auto const operand: std::views::iota(0, 5))
            body.insert(body.end(), { 0x41, 0x00 });
        body.insert(body.end(), { 0x02, 0x40, 0x00, 0x41, 0x00 });
        body.insert(body.end(), branch.begin(), branch.end());
        body.push_back(0x0B);
        body.insert(body.end(), 5, 0x1A);
        body.insert(body.end(), { 0x00, 0x0B });
        body.insert(body.end(), 8, 0x1A);
        auto builder = ModuleBuilder {};
        builder.type(FuncType {})
            .type(FuncType { .params = {}, .results = std::vector<isoline::binary::ValueType>(8, I32) })
            .function(0, {}, std::move(body));
        return validated(builder, FeatureSet::wasm3());
    };
    // br_if 1, then dropping the 8 it leaves.
    auto const brIf = raisedFloor({ 0x0D, 0x01, 0x1A, 0x1A, 0x1A, 0x1A, 0x1A, 0x1A, 0x1A, 0x1A });
    REQUIRE(brIf.has_value());
    CHECK(brIf->functions.at(0) == FrameShape { .maxOperands = 13, .maxLabels = 2 });
    // br_table 1 1: its labels were popped and pushed back, Unknowns supplied, as the shape still counts.
    auto const brTable = raisedFloor({ 0x0E, 0x01, 0x01, 0x01 });
    REQUIRE(brTable.has_value());
    CHECK(brTable->functions.at(0) == FrameShape { .maxOperands = 13, .maxLabels = 2 });
    // br_table 1 (the default label alone) pops what it checks and pushes nothing back.
    auto const defaultOnly = raisedFloor({ 0x0E, 0x00, 0x01 });
    REQUIRE(defaultOnly.has_value());
    CHECK(defaultOnly->functions.at(0) == FrameShape { .maxOperands = 8, .maxLabels = 2 });
}

TEST_CASE("Validator.frameShapeOfBlockParameters")
{
    // i32.const 1 block (param i32) (result i32) i32.const 2 i32.add end drop: the block's parameter
    // stays an operand inside it, beneath the constant.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = { I32 }, .results = { I32 } })
        .function(0, {}, { 0x41, 0x01, 0x02, 0x01, 0x41, 0x02, 0x6A, 0x0B, 0x1A });
    auto const shape = validated(builder, FeatureSet::wasm3());
    REQUIRE(shape.has_value());
    CHECK(shape->functions.at(0) == FrameShape { .maxOperands = 2, .maxLabels = 1 });
}

TEST_CASE("Validator.frameShapeOfIfElse")
{
    // i32.const 0 if (result i32) i32.const 1 else i32.const 3 i32.const 4 i32.const 5 i32.add i32.add
    // end drop: the else branch, which starts again at the if's height, is the deeper one.
    auto const ifElse = voidFunctionOf({ 0x41,
                                         0x00,
                                         0x04,
                                         0x7F,
                                         0x41,
                                         0x01,
                                         0x05,
                                         0x41,
                                         0x03,
                                         0x41,
                                         0x04,
                                         0x41,
                                         0x05,
                                         0x6A,
                                         0x6A,
                                         0x0B,
                                         0x1A });
    auto const shape = validated(ifElse, FeatureSet::wasm3());
    REQUIRE(shape.has_value());
    CHECK(shape->functions.at(0) == FrameShape { .maxOperands = 3, .maxLabels = 1 });
}

TEST_CASE("Validator.frameShapeOfLoops")
{
    // loop block loop i32.const 1 drop end end end: a loop is a label like a block.
    auto const loops =
        voidFunctionOf({ 0x03, 0x40, 0x02, 0x40, 0x03, 0x40, 0x41, 0x01, 0x1A, 0x0B, 0x0B, 0x0B });
    auto const shape = validated(loops, FeatureSet::wasm3());
    REQUIRE(shape.has_value());
    CHECK(shape->functions.at(0) == FrameShape { .maxOperands = 1, .maxLabels = 3 });
}

TEST_CASE("Validator.frameShapeOfTryTable")
{
    // block try_table (catch_all 0) i32.const 1 i32.const 2 drop drop end end: a try_table is a label.
    auto const tryTable = voidFunctionOf(
        { 0x02, 0x40, 0x1F, 0x40, 0x01, 0x02, 0x00, 0x41, 0x01, 0x41, 0x02, 0x1A, 0x1A, 0x0B, 0x0B });
    auto const shape = validated(tryTable, FeatureSet::wasm3());
    REQUIRE(shape.has_value());
    CHECK(shape->functions.at(0) == FrameShape { .maxOperands = 2, .maxLabels = 2 });
}

namespace
{

/// A module of a function $f of type [] -> [i32 x 1000], and a function [] -> [] whose body is
/// @p calls calls of $f, then unreachable.
ModuleBuilder multiValueCalls(uint32_t calls)
{
    auto body = std::vector<uint8_t> {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, calls))
    {
        // Pushed one by one: GCC 14's release build reports inserting a list as a stringop-overflow.
        body.push_back(0x10); // call 0
        body.push_back(0x00);
    }
    body.push_back(0x00);
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = {}, .results = std::vector<isoline::binary::ValueType>(1000, I32) })
        .type(FuncType {})
        .function(0, {}, { 0x00 })
        .function(1, {}, std::move(body));
    return builder;
}

} // namespace

TEST_CASE("Validator.operandStackIsCapped")
{
    // A body's operand stack may hold maxOperandsPerInstruction operands per instruction, plus one
    // function type's results: one call of $f fits (3 instructions: 4 x 3 + 1000 = 1012 >= 1000), the
    // second of two does not (4 x 4 + 1000 = 1016 < 2000), and is the instruction refused.
    auto const one = validated(multiValueCalls(1), FeatureSet::wasm3());
    REQUIRE(one.has_value());
    CHECK(one->functions.at(1) == FrameShape { .maxOperands = 1000, .maxLabels = 0 });

    auto const two = validated(multiValueCalls(2), FeatureSet::wasm3());
    REQUIRE_FALSE(two.has_value());
    CHECK(two.error() == ValidationError { ValidationErrorCode::OperandStackLimitExceeded, 1, 1 });
    CHECK(specMessage(two.error()) == "operand stack limit exceeded");

    // The limit is the embedder's.
    auto const raised = validated(
        multiValueCalls(2), FeatureSet::wasm3(), DecodeLimits { .maxOperandsPerInstruction = 1000 });
    REQUIRE(raised.has_value());
    CHECK(raised->functions.at(1) == FrameShape { .maxOperands = 2000, .maxLabels = 0 });
}

TEST_CASE("Validator.operandStackSlackCoversWideLabels")
{
    // A label's arity may reach maxParams: in unreachable code, a loop of 5000 params pushes all of
    // them at once, which the per-instruction share of a 5-instruction body (4 x 5 = 20) does not
    // cover, so the slack is the wider of maxParams and maxResults (20 + 5000 >= 5000).
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = std::vector<isoline::binary::ValueType>(5000, I32), .results = {} })
        .function(0, {}, { 0x00, 0x03, 0x01, 0x00, 0x0B });
    auto const wide = validated(builder, FeatureSet::wasm3(), DecodeLimits { .maxParams = 5000 });
    REQUIRE(wide.has_value());
    CHECK(wide->functions.at(0) == FrameShape { .maxOperands = 5000, .maxLabels = 1 });
}

TEST_CASE("Validator.implementationLimitsAreDistinguishable")
{
    // Over a limit the embedder may raise, or invalid whatever the limits: only the operand stack
    // cap and the subtype depth are the former.
    for (auto const& row: isoline::validate::ValidationErrorTable)
    {
        INFO("error: " << row.specMessage);
        CHECK(isImplementationLimit(row.code)
              == (row.code == ValidationErrorCode::OperandStackLimitExceeded
                  || row.code == ValidationErrorCode::SubtypeHierarchyTooDeep));
        // A valid module of a proposal no engine runs yet is neither invalid nor past a limit.
        auto const unsupported = row.code == ValidationErrorCode::UnsupportedProposal;
        CHECK(isoline::validate::isUnsupported(row.code) == unsupported);
        CHECK((row.kind == isoline::validate::ValidationErrorKind::Invalid)
              == (!unsupported && row.code != ValidationErrorCode::OperandStackLimitExceeded
                  && row.code != ValidationErrorCode::SubtypeHierarchyTooDeep));
    }
    auto const two = validated(multiValueCalls(2), FeatureSet::wasm3());
    REQUIRE_FALSE(two.has_value());
    CHECK(isImplementationLimit(two.error().code));
    CHECK_FALSE(isImplementationLimit(ValidationErrorCode::TypeMismatch));
}

TEST_CASE("Validator.validateDeepNesting")
{
    constexpr auto Depth = 100'000;
    auto body = std::vector<uint8_t> {};
    body.reserve(std::size_t { 3 } * Depth);
    for ([[maybe_unused]] auto const level: std::views::iota(0, Depth))
        body.insert(body.end(), { 0x02, 0x40 });
    body.insert(body.end(), Depth, 0x0B);
    auto const deep = voidFunctionOf(std::move(body));
    CHECK(validated(deep).has_value());
}

TEST_CASE("Validator.immutableGlobal")
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .global(GlobalType { .type = I32, .mutability = Mutability::Const }, { 0x41, 0x00 })
        .global(GlobalType { .type = I32, .mutability = Mutability::Var }, { 0x41, 0x00 })
        .function(0, {}, { 0x41, 0x01, 0x24, 0x00 });
    CHECK(errorOf(builder) == ValidationErrorCode::ImmutableGlobal);

    auto mutableOne = ModuleBuilder {};
    mutableOne.type(FuncType {})
        .global(GlobalType { .type = I32, .mutability = Mutability::Var }, { 0x41, 0x00 })
        .function(0, {}, { 0x23, 0x00, 0x24, 0x00 });
    CHECK(errorOf(mutableOne) == std::nullopt);

    auto unknown = ModuleBuilder {};
    unknown.type(FuncType {}).function(0, {}, { 0x23, 0x00, 0x1A });
    CHECK(errorOf(unknown) == ValidationErrorCode::UnknownGlobal);
}

TEST_CASE("Validator.alignment")
{
    auto builder = voidFunctionOf({ 0x41, 0x00, 0x28, 0x03, 0x00, 0x1A });
    builder.memory(atLeast(1));
    CHECK(errorOf(builder) == ValidationErrorCode::AlignmentMustNotBeLarger);

    auto natural =
        voidFunctionOf({ 0x41, 0x00, 0x28, 0x02, 0x00, 0x1A, 0x41, 0x00, 0x42, 0x00, 0x3C, 0x00, 0x00 });
    natural.memory(atLeast(1));
    CHECK(errorOf(natural) == std::nullopt);

    // i64.store8 has a natural alignment of one byte.
    auto narrow = voidFunctionOf({ 0x41, 0x00, 0x42, 0x00, 0x3C, 0x01, 0x00 });
    narrow.memory(atLeast(1));
    CHECK(errorOf(narrow) == ValidationErrorCode::AlignmentMustNotBeLarger);

    // A load with no memory, checked before the alignment.
    CHECK(errorOf(voidFunctionOf({ 0x41, 0x00, 0x28, 0x03, 0x00, 0x1A }))
          == ValidationErrorCode::UnknownMemory);
}

namespace
{

/// v128.const of 16 zero bytes.
std::vector<uint8_t> v128Zero()
{
    auto bytes = std::vector<uint8_t> { 0xFD, 0x0C };
    bytes.insert(bytes.end(), 16, 0x00);
    return bytes;
}

/// @p first, then each of @p rest, concatenated.
std::vector<uint8_t> concat(std::vector<uint8_t> first, std::initializer_list<std::vector<uint8_t>> rest)
{
    for (auto const& piece: rest)
        first.insert(first.end(), piece.begin(), piece.end());
    return first;
}

/// A module with one page of memory and one function [] -> [] whose body is @p body.
ModuleBuilder withMemory(std::vector<uint8_t> body)
{
    auto builder = voidFunctionOf(std::move(body));
    builder.memory(atLeast(1));
    return builder;
}

} // namespace

TEST_CASE("Validator.invalidLaneIndex")
{
    // i32x4.extract_lane 4: an i32x4 has lanes 0 .. 3.
    CHECK(errorOf(voidFunctionOf(concat(v128Zero(), { { 0xFD, 0x1B, 0x04, 0x1A } })))
          == ValidationErrorCode::InvalidLaneIndex);
    CHECK(errorOf(voidFunctionOf(concat(v128Zero(), { { 0xFD, 0x1B, 0x03, 0x1A } }))) == std::nullopt);
    // The lane is checked before the operands: on an empty stack, the lane is still the error.
    CHECK(errorOf(voidFunctionOf({ 0xFD, 0x1B, 0x04, 0x1A })) == ValidationErrorCode::InvalidLaneIndex);
    // i8x16.replace_lane 16, and 15.
    CHECK(errorOf(voidFunctionOf(concat(v128Zero(), { { 0x41, 0x00, 0xFD, 0x17, 0x10, 0x1A } })))
          == ValidationErrorCode::InvalidLaneIndex);
    CHECK(errorOf(voidFunctionOf(concat(v128Zero(), { { 0x41, 0x00, 0xFD, 0x17, 0x0F, 0x1A } })))
          == std::nullopt);
    // f64x2.extract_lane 2.
    CHECK(errorOf(voidFunctionOf(concat(v128Zero(), { { 0xFD, 0x21, 0x02, 0x1A } })))
          == ValidationErrorCode::InvalidLaneIndex);

    // i8x16.shuffle chooses among 32 bytes: lane 32 is one too many, 31 the last.
    auto const shuffleWith = [](uint8_t lane) {
        auto shuffle = std::vector<uint8_t> { 0xFD, 0x0D };
        shuffle.insert(shuffle.end(), 15, 0x00);
        shuffle.push_back(lane);
        return concat(v128Zero(), { v128Zero(), shuffle, { 0x1A } });
    };
    CHECK(errorOf(voidFunctionOf(shuffleWith(32))) == ValidationErrorCode::InvalidLaneIndex);
    CHECK(errorOf(voidFunctionOf(shuffleWith(0xFF))) == ValidationErrorCode::InvalidLaneIndex);
    CHECK(errorOf(voidFunctionOf(shuffleWith(31))) == std::nullopt);

    // v128.load32_lane 4 and v128.store64_lane 2, after their memory arguments.
    CHECK(errorOf(withMemory(concat({ 0x41, 0x00 }, { v128Zero(), { 0xFD, 0x56, 0x02, 0x00, 0x04, 0x1A } })))
          == ValidationErrorCode::InvalidLaneIndex);
    CHECK(errorOf(withMemory(concat({ 0x41, 0x00 }, { v128Zero(), { 0xFD, 0x56, 0x02, 0x00, 0x03, 0x1A } })))
          == std::nullopt);
    CHECK(errorOf(withMemory(concat({ 0x41, 0x00 }, { v128Zero(), { 0xFD, 0x5B, 0x03, 0x00, 0x02 } })))
          == ValidationErrorCode::InvalidLaneIndex);
    CHECK(errorOf(withMemory(concat({ 0x41, 0x00 }, { v128Zero(), { 0xFD, 0x5B, 0x03, 0x00, 0x01 } })))
          == std::nullopt);
    // The memory is checked first, then the alignment, then the lane.
    CHECK(errorOf(
              voidFunctionOf(concat({ 0x41, 0x00 }, { v128Zero(), { 0xFD, 0x56, 0x03, 0x00, 0x04, 0x1A } })))
          == ValidationErrorCode::UnknownMemory);
    CHECK(errorOf(withMemory(concat({ 0x41, 0x00 }, { v128Zero(), { 0xFD, 0x56, 0x03, 0x00, 0x04, 0x1A } })))
          == ValidationErrorCode::AlignmentMustNotBeLarger);
    CHECK(specMessage(ValidationErrorCode::InvalidLaneIndex) == "invalid lane index");
}

TEST_CASE("Validator.vectorMemoryAccess")
{
    // The natural alignment of each access is its width: 16, 8, 4, 2 and 1 bytes.
    struct Case
    {
        uint8_t code;
        uint32_t naturalAlignment;
    };
    for (auto const& testCase: { Case { 0x00, 4 },   // v128.load
                                 Case { 0x01, 3 },   // v128.load8x8_s
                                 Case { 0x07, 0 },   // v128.load8_splat
                                 Case { 0x08, 1 },   // v128.load16_splat
                                 Case { 0x5C, 2 },   // v128.load32_zero
                                 Case { 0x5D, 3 } }) // v128.load64_zero
    {
        INFO("code " << int { testCase.code });
        auto const load = [&](uint32_t align) {
            return withMemory({ 0x41, 0x00, 0xFD, testCase.code, static_cast<uint8_t>(align), 0x00, 0x1A });
        };
        CHECK(errorOf(load(testCase.naturalAlignment)) == std::nullopt);
        CHECK(errorOf(load(testCase.naturalAlignment + 1)) == ValidationErrorCode::AlignmentMustNotBeLarger);
    }
    // v128.store pops a v128 and an i32 address; an i32 value is a mismatch.
    CHECK(errorOf(withMemory(concat({ 0x41, 0x00 }, { v128Zero(), { 0xFD, 0x0B, 0x04, 0x00 } })))
          == std::nullopt);
    CHECK(errorOf(withMemory({ 0x41, 0x00, 0x41, 0x00, 0xFD, 0x0B, 0x04, 0x00 }))
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(withMemory({ 0x41, 0x00, 0xFD, 0x0B, 0x05, 0x00 }))
          == ValidationErrorCode::AlignmentMustNotBeLarger);
    // A lane load pops the vector it changes and pushes it back; without it, the i32 address is
    // popped as the vector, a type mismatch.
    CHECK(errorOf(withMemory({ 0x41, 0x00, 0xFD, 0x54, 0x00, 0x00, 0x00, 0x1A }))
          == ValidationErrorCode::TypeMismatch);
    // A load yields a v128, not an i32.
    auto i32Result = i32FunctionOf({ 0x41, 0x00, 0xFD, 0x00, 0x04, 0x00 });
    i32Result.memory(atLeast(1));
    CHECK(errorOf(i32Result) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.v128Constant")
{
    // v128.const is a constant expression.
    auto builder = ModuleBuilder {};
    builder.global(GlobalType { .type = isoline::binary::V128, .mutability = Mutability::Const }, v128Zero());
    CHECK(errorOf(builder) == std::nullopt);
    // Of type v128, so not an i32 global's initializer.
    auto mismatch = ModuleBuilder {};
    mismatch.global(GlobalType { .type = I32, .mutability = Mutability::Const }, v128Zero());
    CHECK(errorOf(mismatch) == ValidationErrorCode::TypeMismatch);
    // A SIMD operator is not constant.
    auto notConstant = ModuleBuilder {};
    notConstant.global(GlobalType { .type = isoline::binary::V128, .mutability = Mutability::Const },
                       concat(v128Zero(), { { 0xFD, 0x4D } }));
    CHECK(errorOf(notConstant) == ValidationErrorCode::ConstantExpressionRequired);
}

TEST_CASE("Validator.memoryInstructions")
{
    auto builder = voidFunctionOf(
        { 0x3F, 0x00, 0x40, 0x00, 0x1A, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0B, 0x00 });
    builder.memory(atLeast(1));
    CHECK(errorOf(builder) == std::nullopt);
    CHECK(errorOf(voidFunctionOf({ 0x3F, 0x00, 0x1A })) == ValidationErrorCode::UnknownMemory);
}

TEST_CASE("Validator.refFuncUndeclared")
{
    auto const undeclared = voidFunctionOf({ 0xD2, 0x00, 0x1A });
    CHECK(errorOf(undeclared) == ValidationErrorCode::UndeclaredFunctionReference);

    // An export declares it, and so does a declarative element segment.
    auto exported = voidFunctionOf({ 0xD2, 0x00, 0x1A });
    exported.exportFunction("f", 0);
    CHECK(errorOf(exported) == std::nullopt);
    auto declared = voidFunctionOf({ 0xD2, 0x00, 0x1A });
    declared.element({ 0x03, 0x00, 0x01, 0x00 });
    CHECK(errorOf(declared) == std::nullopt);
    // So does a global initializer.
    auto global = voidFunctionOf({ 0xD2, 0x00, 0x1A });
    global.global(GlobalType { .type = FuncRef, .mutability = Mutability::Const }, { 0xD2, 0x00 });
    CHECK(errorOf(global) == std::nullopt);

    CHECK(errorOf(voidFunctionOf({ 0xD2, 0x01, 0x1A })) == ValidationErrorCode::UnknownFunction);
}

TEST_CASE("Validator.references")
{
    // ref.null funcref ref.is_null.
    CHECK(errorOf(i32FunctionOf({ 0xD0, 0x70, 0xD1 })) == std::nullopt);
    CHECK(errorOf(i32FunctionOf({ 0x41, 0x00, 0xD1 })) == ValidationErrorCode::TypeMismatch);
    // Untyped select takes numbers only; typed select takes references.
    CHECK(errorOf(voidFunctionOf({ 0xD0, 0x70, 0xD0, 0x70, 0x41, 0x00, 0x1B, 0x1A }))
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(voidFunctionOf({ 0xD0, 0x70, 0xD0, 0x70, 0x41, 0x00, 0x1C, 0x01, 0x70, 0x1A }))
          == std::nullopt);
    CHECK(errorOf(voidFunctionOf({ 0x41, 0x01, 0x42, 0x02, 0x41, 0x00, 0x1B, 0x1A }))
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(voidFunctionOf({ 0x41, 0x01, 0x41, 0x02, 0x41, 0x00, 0x1B, 0x1A })) == std::nullopt);
    // Typed select names exactly one type.
    CHECK(errorOf(voidFunctionOf({ 0x41, 0x01, 0x41, 0x02, 0x41, 0x00, 0x1C, 0x02, 0x7F, 0x7F, 0x1A }))
          == ValidationErrorCode::InvalidResultArity);
}

TEST_CASE("Validator.calls")
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = { I32 }, .results = { I64 } })
        .function(0, {}, { 0x41, 0x00, 0x10, 0x01, 0x1A })
        .function(1, {}, { 0x42, 0x00 });
    CHECK(errorOf(builder) == std::nullopt);
    CHECK(errorOf(voidFunctionOf({ 0x10, 0x01 })) == ValidationErrorCode::UnknownFunction);
    CHECK(errorOf(voidFunctionOf({ 0x10, 0x00, 0x10, 0x00 })) == std::nullopt);

    // call_indirect needs a table of functions and a known type.
    CHECK(errorOf(voidFunctionOf({ 0x41, 0x00, 0x11, 0x00, 0x00 })) == ValidationErrorCode::UnknownTable);
    auto indirect = voidFunctionOf({ 0x41, 0x00, 0x11, 0x00, 0x00 });
    indirect.table(TableType { .element = FuncRef, .limits = atLeast(1) });
    CHECK(errorOf(indirect) == std::nullopt);
    auto unknownType = voidFunctionOf({ 0x41, 0x00, 0x11, 0x07, 0x00 });
    unknownType.table(TableType { .element = FuncRef, .limits = atLeast(1) });
    CHECK(errorOf(unknownType) == ValidationErrorCode::UnknownType);
    auto externTable = voidFunctionOf({ 0x41, 0x00, 0x11, 0x00, 0x00 });
    externTable.table(TableType { .element = isoline::binary::ExternRef, .limits = atLeast(1) });
    CHECK(errorOf(externTable) == ValidationErrorCode::TypeMismatch);

    // Active, table 0, offset (i32.const 0), funcref expressions: (i32.const 0) is no funcref.
    auto i32Item = voidFunctionOf({});
    i32Item.table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .element({ 0x04, 0x41, 0x00, 0x0B, 0x01, 0x41, 0x00, 0x0B });
    CHECK(errorOf(i32Item) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.tags")
{
    // A tag names a function type without results: its params are the exceptions' payload.
    auto const features = FeatureSet::wasm3();
    auto const message = [&](ModuleBuilder const& builder) {
        auto const result = validated(builder, features);
        REQUIRE_FALSE(result.has_value());
        return specMessage(result.error());
    };
    auto valid = ModuleBuilder {};
    valid.type(FuncType { .params = { I32 }, .results = {} })
        .importTag("m", "t", 0)
        .tag(0)
        .exportEntity("imported", ExternKind::Tag, 0)
        .exportEntity("defined", ExternKind::Tag, 1);
    CHECK(validated(valid, features).has_value());

    auto unknownType = ModuleBuilder {};
    unknownType.type(FuncType {}).tag(7);
    CHECK(message(unknownType) == "unknown type 7");
    auto unknownImportType = ModuleBuilder {};
    unknownImportType.importTag("m", "t", 0);
    CHECK(message(unknownImportType) == "unknown type 0");

    auto unknownExport = ModuleBuilder {};
    unknownExport.type(FuncType {}).tag(0).exportEntity("t", ExternKind::Tag, 1);
    CHECK(message(unknownExport) == "unknown tag 1");
}

TEST_CASE("Validator.nonEmptyTagResult")
{
    auto const features = FeatureSet::wasm3();
    auto const returning = FuncType { .params = {}, .results = { I32 } };
    auto defined = ModuleBuilder {};
    defined.type(returning).tag(0);
    auto const definedResult = validated(defined, features);
    REQUIRE_FALSE(definedResult.has_value());
    CHECK(definedResult.error() == ValidationError { ValidationErrorCode::NonEmptyTagResultType });
    CHECK(specMessage(definedResult.error()) == "non-empty tag result type");
    auto imported = ModuleBuilder {};
    imported.type(returning).importTag("m", "t", 0);
    CHECK(errorOf(imported, features) == ValidationErrorCode::NonEmptyTagResultType);
}

namespace
{

/// A module of exception handling: type 0 [i32] -> [], the type of tag 0; type 1 [] -> [], of the one
/// function, whose body is @p body; then @p types.
ModuleBuilder throwingModule(std::vector<uint8_t> body, std::initializer_list<FuncType> types = {})
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = {} }).type(FuncType {});
    for (auto const& type: types)
        builder.type(type);
    builder.tag(0).function(1, {}, std::move(body));
    return builder;
}

/// The message validating @p builder's module, which must be invalid, reports under 3.0.
std::string invalidMessage(ModuleBuilder const& builder)
{
    auto const result = validated(builder, FeatureSet::wasm3());
    REQUIRE_FALSE(result.has_value());
    return specMessage(result.error());
}

} // namespace

TEST_CASE("Validator.throwMismatchDetail")
{
    // throw pops its tag's params at once, as valid.ml does, and names them and what the block has.
    CHECK(invalidMessage(throwingModule({ 0x08, 0x00 }))
          == "type mismatch: instruction requires [i32] but stack has []");
    CHECK(invalidMessage(throwingModule({ 0x42, 0x00, 0x08, 0x00 }))
          == "type mismatch: instruction requires [i32] but stack has [i64]");
    auto const result = validated(throwingModule({ 0x08, 0x00 }), FeatureSet::wasm3());
    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error().mismatch.has_value());
    CHECK(result.error().mismatch->required == std::vector { I32 });
    CHECK(result.error().mismatch->actual.empty());
    // Only the block's operands are the stack's: one beneath the block is not.
    CHECK(invalidMessage(throwingModule({ 0x41, 0x00, 0x02, 0x40, 0x08, 0x00, 0x0B, 0x1A }))
          == "type mismatch: instruction requires [i32] but stack has []");
    // An unreachable block's stack supplies operands of unknown type beneath its own, spelled bot.
    auto twoParams = ModuleBuilder {};
    twoParams.type(FuncType { .params = { I32, I32 }, .results = {} })
        .type(FuncType {})
        .tag(0)
        .function(1, {}, { 0x00, 0x42, 0x00, 0x08, 0x00 });
    CHECK(invalidMessage(twoParams)
          == "type mismatch: instruction requires [i32 i32] but stack has [bot i64]");
    // A reference is spelled as the text format writes it.
    CHECK(invalidMessage(throwingModule({ 0xD0, 0x69, 0x08, 0x00 }))
          == "type mismatch: instruction requires [i32] but stack has [(ref null exn)]");
    // Enough operands of the right types pass, and the stack is polymorphic afterwards.
    CHECK(validated(throwingModule({ 0x41, 0x07, 0x08, 0x00, 0x6A, 0x1A }), FeatureSet::wasm3()).has_value());
    CHECK(validated(throwingModule({ 0x00, 0x08, 0x00 }), FeatureSet::wasm3()).has_value());
    // An operand of unknown type on the stack, unreachable select's, matches the i32 too.
    CHECK(validated(throwingModule({ 0x00, 0x1B, 0x08, 0x00 }), FeatureSet::wasm3()).has_value());
    // The error records the operands, and compares by them.
    auto const missing = validated(throwingModule({ 0x42, 0x00, 0x08, 0x00 }), FeatureSet::wasm3());
    REQUIRE_FALSE(missing.has_value());
    CHECK(
        missing.error()
        == ValidationError { ValidationErrorCode::TypeMismatch,
                             0,
                             1,
                             std::nullopt,
                             isoline::validate::OperandMismatch { .required = { I32 }, .actual = { I64 } } });
    CHECK(
        missing.error()
        != ValidationError { ValidationErrorCode::TypeMismatch,
                             0,
                             1,
                             std::nullopt,
                             isoline::validate::OperandMismatch { .required = { I32 }, .actual = { I32 } } });
    CHECK(invalidMessage(throwingModule({ 0x08, 0x01 })) == "unknown tag 1");
}

TEST_CASE("Validator.typeText")
{
    // valid.ml's string_of_valtype, as type mismatches spell their operands.
    using isoline::binary::AbstractHeapType;
    using isoline::binary::Nullable;
    using isoline::validate::resultTypeText;
    using isoline::validate::typeText;
    CHECK(typeText(I64) == "i64");
    CHECK(typeText(isoline::binary::V128) == "v128");
    CHECK(typeText(std::nullopt) == "bot");
    CHECK(typeText(FuncRef) == "(ref null func)");
    CHECK(typeText(isoline::binary::NonNullFuncRef) == "(ref func)");
    CHECK(typeText(isoline::binary::concreteRef(3, Nullable::No)) == "(ref 3)");
    CHECK(typeText(isoline::binary::concreteRef(3, Nullable::Yes)) == "(ref null 3)");
    CHECK(typeText(isoline::binary::ValueType { .kind = isoline::binary::ValueKind::Ref,
                                                .nullable = Nullable::No,
                                                .heap = { .kind = AbstractHeapType::Bot } })
          == "(ref something)");
    CHECK(resultTypeText(std::vector { I32, isoline::binary::ExnRef }) == "[i32 (ref null exn)]");
    CHECK(resultTypeText(std::vector<isoline::binary::ValueType> {}) == "[]");
}

TEST_CASE("Validator.throwRef")
{
    CHECK(validated(throwingModule({ 0xD0, 0x69, 0x0A }), FeatureSet::wasm3()).has_value());
    CHECK(validated(throwingModule({ 0xD0, 0x74, 0x0A }), FeatureSet::wasm3()).has_value()); // nullexnref
    CHECK(validated(throwingModule({ 0x00, 0x0A }), FeatureSet::wasm3()).has_value());
    CHECK(errorOf(throwingModule({ 0xD0, 0x70, 0x0A }), FeatureSet::wasm3())
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(throwingModule({ 0x0A }), FeatureSet::wasm3()) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.tryTableClauses")
{
    auto const features = FeatureSet::wasm3();
    auto const valid = [&](std::vector<uint8_t> body, std::initializer_list<FuncType> types = {}) {
        return validated(throwingModule(std::move(body), types), features).has_value();
    };
    auto const error = [&](std::vector<uint8_t> body, std::initializer_list<FuncType> types = {}) {
        return errorOf(throwingModule(std::move(body), types), features);
    };
    auto const exnRef = isoline::binary::ExnRef;
    // block (result i32) try_table (catch 0 0) i32.const 1 throw 0 end i32.const 0 end drop: catch hands
    // the tag's params, [i32], to the block, which carries [i32].
    CHECK(valid({ 0x02,
                  0x7F,
                  0x1F,
                  0x40,
                  0x01,
                  0x00,
                  0x00,
                  0x00,
                  0x41,
                  0x01,
                  0x08,
                  0x00,
                  0x0B,
                  0x41,
                  0x00,
                  0x0B,
                  0x1A }));
    // catch_ref hands [i32 (ref exn)]: to a block of [i32 exnref] (type 2), not to one of [i32].
    CHECK(valid({ 0x02, 0x02, 0x1F, 0x40, 0x01, 0x01, 0x00, 0x00, 0x0B, 0x00, 0x0B, 0x1A, 0x1A },
                { FuncType { .params = {}, .results = { I32, exnRef } } }));
    CHECK(error({ 0x02, 0x7F, 0x1F, 0x40, 0x01, 0x01, 0x00, 0x00, 0x0B, 0x00, 0x0B, 0x1A })
          == ValidationErrorCode::TypeMismatch);
    // catch_all hands nothing; catch_all_ref (ref exn), which an exnref label takes.
    CHECK(valid({ 0x1F, 0x40, 0x01, 0x02, 0x00, 0x0B }));
    CHECK(error({ 0x02, 0x7F, 0x1F, 0x40, 0x01, 0x02, 0x00, 0x0B, 0x00, 0x0B, 0x1A })
          == ValidationErrorCode::TypeMismatch);
    CHECK(valid({ 0x02, 0x69, 0x1F, 0x40, 0x01, 0x03, 0x00, 0x0B, 0xD0, 0x69, 0x0B, 0x1A }));
    CHECK(error({ 0x1F, 0x40, 0x01, 0x03, 0x00, 0x0B }) == ValidationErrorCode::TypeMismatch);
    // A clause's label counts from outside the try_table: label 0 is the function's here, which has no
    // results, though the try_table's own label would take an i32.
    CHECK(valid({ 0x1F, 0x7F, 0x01, 0x02, 0x00, 0x41, 0x00, 0x0B, 0x1A }));
    CHECK(invalidMessage(throwingModule({ 0x1F, 0x40, 0x01, 0x02, 0x01, 0x0B })) == "unknown label 1");
    CHECK(invalidMessage(throwingModule({ 0x1F, 0x40, 0x01, 0x00, 0x05, 0x00, 0x0B })) == "unknown tag 5");
    // A try_table takes its params as a block does, and is branched to as one.
    CHECK(valid({ 0x41, 0x01, 0x1F, 0x02, 0x00, 0x0C, 0x00, 0x0B, 0x1A },
                { FuncType { .params = { I32 }, .results = { I32 } } }));
    CHECK(error({ 0x1F, 0x02, 0x00, 0x0B, 0x1A }, { FuncType { .params = { I32 }, .results = { I32 } } })
          == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.functionIndicesAreFuncrefs")
{
    // A segment of function indices is a funcref segment; the binary format can say nothing else, so
    // the externref one is built as data.
    auto builder = voidFunctionOf({});
    builder.table(TableType { .element = isoline::binary::ExternRef, .limits = atLeast(1) })
        .element({ 0x01, 0x00, 0x01, 0x00 }); // passive, elemkind funcref, function 0
    auto const bytes = builder.build();
    auto decoded = decodeModule(bytes, FeatureSet::wasm2());
    REQUIRE(decoded.has_value());
    REQUIRE(validateModule(*decoded, FeatureSet::wasm2()).has_value());
    decoded->elements[0].type = isoline::binary::ExternRef;
    auto const result = validateModule(*decoded, FeatureSet::wasm2());
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.tableInstructions")
{
    // table.size, table.get, table.set, table.grow, table.fill on table 0, then elem.drop 0.
    auto builder = voidFunctionOf({ 0xFC, 0x10, 0x00, 0x1A, 0x41, 0x00, 0x41, 0x00, 0x25, 0x00, 0x26,
                                    0x00, 0xD0, 0x70, 0x41, 0x01, 0xFC, 0x0F, 0x00, 0x1A, 0x41, 0x00,
                                    0xD0, 0x70, 0x41, 0x01, 0xFC, 0x11, 0x00, 0xFC, 0x0D, 0x00 });
    builder.table(TableType { .element = FuncRef, .limits = atLeast(1) }).element({ 0x01, 0x00, 0x00 });
    CHECK(errorOf(builder) == std::nullopt);
    CHECK(errorOf(voidFunctionOf({ 0xFC, 0x0D, 0x00 })) == ValidationErrorCode::UnknownElemSegment);
    CHECK(errorOf(voidFunctionOf({ 0xFC, 0x10, 0x00, 0x1A })) == ValidationErrorCode::UnknownTable);

    // table.copy between tables of different element types.
    auto mixed = voidFunctionOf({ 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0E, 0x00, 0x01 });
    mixed.table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .table(TableType { .element = isoline::binary::ExternRef, .limits = atLeast(1) });
    CHECK(errorOf(mixed) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.duplicateExport")
{
    auto builder = voidFunctionOf({});
    builder.exportFunction("a", 0).exportFunction("a", 0);
    CHECK(errorOf(builder) == ValidationErrorCode::DuplicateExportName);

    auto distinct = voidFunctionOf({});
    distinct.exportFunction("a", 0).exportFunction("b", 0);
    CHECK(errorOf(distinct) == std::nullopt);

    // Names sort out of declaration order, and the duplicates are not adjacent.
    auto scattered = voidFunctionOf({});
    scattered.exportFunction("c", 0).exportFunction("a", 0).exportFunction("b", 0).exportFunction("a", 0);
    CHECK(errorOf(scattered) == ValidationErrorCode::DuplicateExportName);

    // Checked in declaration order: an unknown index before the first duplicate is reported first,
    // and a duplicate before an unknown index is.
    auto unknownFirst = voidFunctionOf({});
    unknownFirst.exportFunction("a", 0).exportFunction("b", 7).exportFunction("a", 0);
    CHECK(errorOf(unknownFirst) == ValidationErrorCode::UnknownFunction);
    auto duplicateFirst = voidFunctionOf({});
    duplicateFirst.exportFunction("a", 0).exportFunction("a", 0).exportFunction("b", 7);
    CHECK(errorOf(duplicateFirst) == ValidationErrorCode::DuplicateExportName);

    auto unknown = voidFunctionOf({});
    unknown.exportEntity("m", ExternKind::Memory, 0);
    CHECK(errorOf(unknown) == ValidationErrorCode::UnknownMemory);
    auto unknownFunction = voidFunctionOf({});
    unknownFunction.exportFunction("f", 1);
    auto const result = validated(unknownFunction);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error()
          == ValidationError { ValidationErrorCode::UnknownFunction, NoFunction, NoInstruction, 1 });
}

TEST_CASE("Validator.constExpr")
{
    auto builder = ModuleBuilder {};
    builder.global(GlobalType { .type = I32, .mutability = Mutability::Const },
                   { 0x41, 0x01, 0x41, 0x02, 0x6A });
    CHECK(errorOf(builder) == ValidationErrorCode::ConstantExpressionRequired);
    CHECK(errorOf(builder, FeatureSet::wasm2().with(Feature::ExtendedConst)) == std::nullopt);

    // A constant expression is typed as a body is.
    auto wrongType = ModuleBuilder {};
    wrongType.global(GlobalType { .type = I32, .mutability = Mutability::Const }, { 0x42, 0x01 });
    CHECK(errorOf(wrongType) == ValidationErrorCode::TypeMismatch);

    // global.get sees only imported globals, and only immutable ones are constant.
    auto defined = ModuleBuilder {};
    defined.global(GlobalType { .type = I32, .mutability = Mutability::Const }, { 0x41, 0x01 })
        .global(GlobalType { .type = I32, .mutability = Mutability::Const }, { 0x23, 0x00 });
    CHECK(errorOf(defined) == ValidationErrorCode::UnknownGlobal);
    auto imported = ModuleBuilder {};
    imported.importGlobal("env", "g", GlobalType { .type = I32, .mutability = Mutability::Const })
        .global(GlobalType { .type = I32, .mutability = Mutability::Const }, { 0x23, 0x00 });
    CHECK(errorOf(imported) == std::nullopt);
    auto importedMutable = ModuleBuilder {};
    importedMutable.importGlobal("env", "g", GlobalType { .type = I32, .mutability = Mutability::Var })
        .global(GlobalType { .type = I32, .mutability = Mutability::Const }, { 0x23, 0x00 });
    CHECK(errorOf(importedMutable) == ValidationErrorCode::ConstantExpressionRequired);
}

TEST_CASE("Validator.elementSegments")
{
    // Active, table 0, offset (i32.const 0), function indices.
    auto builder = voidFunctionOf({});
    builder.table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .element({ 0x00, 0x41, 0x00, 0x0B, 0x01, 0x00 });
    CHECK(errorOf(builder) == std::nullopt);

    auto noTable = voidFunctionOf({});
    noTable.element({ 0x00, 0x41, 0x00, 0x0B, 0x01, 0x00 });
    CHECK(errorOf(noTable) == ValidationErrorCode::UnknownTable);

    auto unknownFunction = voidFunctionOf({});
    unknownFunction.table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .element({ 0x00, 0x41, 0x00, 0x0B, 0x01, 0x05 });
    CHECK(errorOf(unknownFunction) == ValidationErrorCode::UnknownFunction);

    auto i64Offset = voidFunctionOf({});
    i64Offset.table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .element({ 0x00, 0x42, 0x00, 0x0B, 0x01, 0x00 });
    CHECK(errorOf(i64Offset) == ValidationErrorCode::TypeMismatch);

    // A funcref segment into an externref table.
    auto externTable = voidFunctionOf({});
    externTable.table(TableType { .element = isoline::binary::ExternRef, .limits = atLeast(1) })
        .element({ 0x00, 0x41, 0x00, 0x0B, 0x01, 0x00 });
    CHECK(errorOf(externTable) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.limits")
{
    auto tooLarge = ModuleBuilder {};
    tooLarge.memory(atLeast(65537));
    CHECK(errorOf(tooLarge) == ValidationErrorCode::MemorySizeMustBeAtMost);
    auto tooLargeMax = ModuleBuilder {};
    tooLargeMax.memory(between(1, 65537));
    CHECK(errorOf(tooLargeMax) == ValidationErrorCode::MemorySizeMustBeAtMost);
    auto inverted = ModuleBuilder {};
    inverted.memory(between(2, 1));
    CHECK(errorOf(inverted) == ValidationErrorCode::SizeMinimumMustNotBeGreaterThanMaximum);
    auto full = ModuleBuilder {};
    full.memory(between(65536, 65536));
    CHECK(errorOf(full) == std::nullopt);
    auto invertedTable = ModuleBuilder {};
    invertedTable.table(TableType { .element = FuncRef, .limits = between(2, 1) });
    CHECK(errorOf(invertedTable) == ValidationErrorCode::SizeMinimumMustNotBeGreaterThanMaximum);
}

TEST_CASE("Validator.invalidPageSize")
{
    auto const all = FeatureSet::all();
    auto const memoryOf = [](uint8_t pageSizeLog2,
                             Limits const& limits = Limits { .min = 1, .max = std::nullopt }) {
        auto builder = ModuleBuilder {};
        builder.memory(MemoryType { .limits = limits, .pageSizeLog2 = pageSizeLog2 });
        return builder;
    };
    // Only 1-byte and 64 KiB pages are valid; spec custom-page-sizes-invalid.wast tries 2 to 2^17.
    CHECK(errorOf(memoryOf(0), all) == std::nullopt);
    CHECK(errorOf(memoryOf(16), all) == std::nullopt);
    for (auto const exponent: { 1, 12, 15, 17, 63 })
    {
        INFO("exponent " << exponent);
        CHECK(errorOf(memoryOf(static_cast<uint8_t>(exponent)), all)
              == ValidationErrorCode::InvalidCustomPageSize);
    }
    auto const result = validated(memoryOf(12), all);
    REQUIRE_FALSE(result.has_value());
    CHECK(specMessage(result.error()) == "invalid custom page size");

    // 1-byte pages: as many as the address type's largest address (spec memory_max*.wast).
    auto const i32Pages = [](uint64_t min) {
        return Limits { .min = min, .max = std::nullopt };
    };
    auto const i64Pages = [](uint64_t min) {
        return Limits { .min = min, .max = std::nullopt, .addressType = isoline::binary::AddressType::I64 };
    };
    CHECK(errorOf(memoryOf(0, i32Pages(0xFFFF'FFFF)), all) == std::nullopt);
    CHECK(errorOf(memoryOf(0, i32Pages(uint64_t { 1 } << 32)), all)
          == ValidationErrorCode::MemorySizeMustBeAtMost);
    CHECK(errorOf(memoryOf(0, i64Pages(~uint64_t { 0 })), all) == std::nullopt);
    CHECK(errorOf(memoryOf(16, i64Pages(uint64_t { 1 } << 48)), all) == std::nullopt);
    CHECK(errorOf(memoryOf(16, i64Pages((uint64_t { 1 } << 48) + 1)), all)
          == ValidationErrorCode::MemorySizeMustBeAtMost);
    // The message names the bound of the memory's own page size.
    auto const tooLarge = validated(memoryOf(0, i32Pages(uint64_t { 1 } << 32)), all);
    REQUIRE_FALSE(tooLarge.has_value());
    CHECK(specMessage(tooLarge.error()) == "memory size must be at most 4294967295 pages for i32");
    auto const tooLarge64k = validated(memoryOf(16, i32Pages(65'537)), all);
    REQUIRE_FALSE(tooLarge64k.has_value());
    CHECK(specMessage(tooLarge64k.error()) == "memory size must be at most 2^16 pages (4 GiB) for i32");
}

TEST_CASE("Validator.counts")
{
    auto memories = ModuleBuilder {};
    memories.memory(atLeast(1)).memory(atLeast(1));
    CHECK(errorOf(memories, FeatureSet::wasm2().with(Feature::MultiMemory)) == std::nullopt);
    auto tables = ModuleBuilder {};
    tables.table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .table(TableType { .element = FuncRef, .limits = atLeast(1) });
    CHECK(errorOf(tables) == std::nullopt);
    CHECK(errorOf(tables, FeatureSet::none()) == ValidationErrorCode::MultipleTables);
}

TEST_CASE("Validator.multipleMemories")
{
    // The decoder reads up to DecodeLimits::maxMemories; the validator allows one before multi-memory.
    auto memories = ModuleBuilder {};
    memories.memory(atLeast(1)).memory(atLeast(1));
    CHECK(errorOf(memories) == ValidationErrorCode::MultipleMemories);
}

TEST_CASE("Validator.memoryIndexImmediates")
{
    auto const twoMemories = [](std::vector<uint8_t> body) {
        auto builder = voidFunctionOf(std::move(body));
        builder.memory(atLeast(1)).memory(atLeast(1));
        return builder;
    };
    auto const wasm3 = FeatureSet::wasm3();
    // i32.load from memory 1 is valid; from memory 2 it names no memory.
    CHECK(errorOf(twoMemories({ 0x41, 0x00, 0x28, 0x42, 0x01, 0x00, 0x1A }), wasm3) == std::nullopt);
    CHECK(errorOf(twoMemories({ 0x41, 0x00, 0x28, 0x42, 0x02, 0x00, 0x1A }), wasm3)
          == ValidationErrorCode::UnknownMemory);
    // The alignment field's six bits reach 63; validation bounds them by the natural alignment.
    CHECK(errorOf(twoMemories({ 0x41, 0x00, 0x28, 0x43, 0x01, 0x00, 0x1A }), wasm3)
          == ValidationErrorCode::AlignmentMustNotBeLarger);
    CHECK(errorOf(twoMemories({ 0x41, 0x00, 0x28, 0x3F, 0x00, 0x1A }), wasm3)
          == ValidationErrorCode::AlignmentMustNotBeLarger);
    // memory.size, memory.grow, memory.fill and memory.copy (either side) name their memories by
    // index; memory 1 exists, memory 2 does not.
    struct Row
    {
        std::vector<uint8_t> body;
        std::optional<ValidationErrorCode> expected;
    };
    auto const rows = std::to_array<Row>({
        { .body = { 0x3F, 0x01, 0x1A }, .expected = std::nullopt },
        { .body = { 0x3F, 0x02, 0x1A }, .expected = ValidationErrorCode::UnknownMemory },
        { .body = { 0x41, 0x00, 0x40, 0x01, 0x1A }, .expected = std::nullopt },
        { .body = { 0x41, 0x00, 0x40, 0x02, 0x1A }, .expected = ValidationErrorCode::UnknownMemory },
        { .body = { 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0B, 0x01 }, .expected = std::nullopt },
        { .body = { 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0B, 0x02 },
          .expected = ValidationErrorCode::UnknownMemory },
        { .body = { 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0A, 0x00, 0x01 }, .expected = std::nullopt },
        { .body = { 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0A, 0x01, 0x02 }, // source
          .expected = ValidationErrorCode::UnknownMemory },
        { .body = { 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0A, 0x02, 0x01 }, // destination
          .expected = ValidationErrorCode::UnknownMemory },
        // i32.store to memory 1, then to memory 2.
        { .body = { 0x41, 0x00, 0x41, 0x00, 0x36, 0x42, 0x01, 0x00 }, .expected = std::nullopt },
        { .body = { 0x41, 0x00, 0x41, 0x00, 0x36, 0x42, 0x02, 0x00 },
          .expected = ValidationErrorCode::UnknownMemory },
    });
    auto index = 0;
    for (auto const& row: rows)
    {
        INFO("row " << index++);
        CHECK(errorOf(twoMemories(row.body), wasm3) == row.expected);
    }

    // v128.load8_lane lane 0 from memory 1, then from memory 2.
    auto const laneLoad = [](uint8_t memory) {
        auto body = std::vector<uint8_t> { 0x41, 0x00, 0xFD, 0x0C };
        body.insert(body.end(), 16, 0x00);
        body.insert(body.end(), { 0xFD, 0x54, 0x40, memory, 0x00, 0x00, 0x1A });
        return body;
    };
    CHECK(errorOf(twoMemories(laneLoad(1)), wasm3) == std::nullopt);
    CHECK(errorOf(twoMemories(laneLoad(2)), wasm3) == ValidationErrorCode::UnknownMemory);

    // memory.init of data segment 0 into memory 1, then into memory 2.
    auto const memoryInit = [&](uint8_t memory) {
        auto builder = twoMemories({ 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x08, 0x00, memory });
        builder.dataCount(1).data({ 0x01, 0x00 }); // one passive, empty segment
        return builder;
    };
    CHECK(errorOf(memoryInit(1), wasm3) == std::nullopt);
    CHECK(errorOf(memoryInit(2), wasm3) == ValidationErrorCode::UnknownMemory);
}

TEST_CASE("Validator.startFunction")
{
    auto valid = voidFunctionOf({});
    valid.start(0);
    CHECK(errorOf(valid) == std::nullopt);
    auto withParam = functionOf(FuncType { .params = { I32 }, .results = {} }, {});
    withParam.start(0);
    CHECK(errorOf(withParam) == ValidationErrorCode::StartFunction);
    auto unknown = voidFunctionOf({});
    unknown.start(1);
    CHECK(errorOf(unknown) == ValidationErrorCode::UnknownFunction);
}

TEST_CASE("Validator.resultArity")
{
    // Before multi-value, a function type has at most one result.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = {}, .results = { I32, I32 } });
    CHECK(errorOf(builder, FeatureSet::none()) == ValidationErrorCode::InvalidResultArity);
    CHECK(errorOf(builder) == std::nullopt);
    auto single = ModuleBuilder {};
    single.type(FuncType { .params = {}, .results = { I32 } });
    CHECK(errorOf(single, FeatureSet::none()) == std::nullopt);
}

TEST_CASE("Validator.errorPosition")
{
    // An imported function comes first in the function index space.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).importFunction("env", "f", 0).function(0, {}, { 0x01, 0x20, 0x00 });
    auto const result = validated(builder);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == ValidationError { ValidationErrorCode::UnknownLocal, 1, 1, 0 });

    auto unknownType = ModuleBuilder {};
    unknownType.type(FuncType {}).importFunction("env", "f", 3);
    CHECK(errorOf(unknownType) == ValidationErrorCode::UnknownType);
}

TEST_CASE("Validator.specMessages")
{
    CHECK(specMessage(ValidationErrorCode::TypeMismatch) == "type mismatch");
    CHECK(specMessage(ValidationErrorCode::UnknownElemSegment) == "unknown elem segment");
    CHECK(specMessage(ValidationErrorCode::AlignmentMustNotBeLarger)
          == "alignment must not be larger than natural");
    CHECK(specMessage(ValidationErrorCode::MemorySizeMustBeAtMost) == "memory size must be at most");
    CHECK(specMessage(ValidationErrorCode::UndeclaredFunctionReference) == "undeclared function reference");
    // WebAssembly 3.0's wording, which the 3.0 suite asserts.
    CHECK(specMessage(ValidationErrorCode::ImmutableGlobal) == "immutable global");
    CHECK(specMessage(ValidationErrorCode::UninitializedLocal) == "uninitialized local");
}

TEST_CASE("Validator.messagesNameTheUnknownIndex")
{
    // The reference interpreter appends the index an unknown or undeclared entity has, and the spec
    // suite asserts it ("unknown memory 1"); errors without an index keep the bare message.
    auto const messageOf = [](ModuleBuilder const& builder) {
        auto const result = validated(builder);
        REQUIRE_FALSE(result.has_value());
        return specMessage(result.error());
    };
    CHECK(messageOf(functionOf(FuncType {}, { 0x20, 0x05, 0x1A }, { I32 })) == "unknown local 5");
    CHECK(messageOf(voidFunctionOf({ 0x23, 0x03, 0x1A })) == "unknown global 3");
    // The largest index is an index too; the interpreter spells it unsigned (I32.to_string_u).
    CHECK(messageOf(voidFunctionOf({ 0x23, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F, 0x1A }))
          == "unknown global 4294967295");
    CHECK(messageOf(voidFunctionOf({ 0x0C, 0x02 })) == "unknown label 2");
    CHECK(messageOf(voidFunctionOf({ 0x41, 0x00, 0x28, 0x02, 0x00, 0x1A })) == "unknown memory 0");
    CHECK(messageOf(voidFunctionOf({ 0xD2, 0x00, 0x1A })) == "undeclared function reference 0");
    CHECK(messageOf(voidFunctionOf({ 0x10, 0x04 })) == "unknown function 4");
    CHECK(messageOf(voidFunctionOf({ 0xFC, 0x0D, 0x02 })) == "unknown elem segment 2");
    CHECK(messageOf(i32FunctionOf({ 0x42, 0x00 })) == "type mismatch");
    auto exported = voidFunctionOf({});
    exported.exportEntity("m", ExternKind::Memory, 1);
    CHECK(messageOf(exported) == "unknown memory 1");
}

namespace
{

/// Limits of at least @p min pages or elements, unbounded, of i64 addresses.
Limits atLeast64(uint64_t min)
{
    return Limits { .min = min, .max = std::nullopt, .addressType = isoline::binary::AddressType::I64 };
}

/// The error validating @p builder's module under WebAssembly 3.0 reports, or nullopt when it is valid.
std::optional<ValidationErrorCode> error3Of(ModuleBuilder const& builder)
{
    return errorOf(builder, FeatureSet::wasm3());
}

} // namespace

TEST_CASE("Validator.offsetOutOfRange")
{
    // i32.load offset=2^32: an offset an i32 memory cannot reach, after i32/i64.const 0.
    auto const load = [](uint8_t constOpcode) {
        return voidFunctionOf({ constOpcode, 0x00, 0x28, 0x02, 0x80, 0x80, 0x80, 0x80, 0x10, 0x1A });
    };
    auto narrow = load(0x41);
    narrow.memory(atLeast(1));
    CHECK(error3Of(narrow) == ValidationErrorCode::OffsetOutOfRange);
    CHECK(specMessage(ValidationErrorCode::OffsetOutOfRange) == "offset out of range");
    auto wide = load(0x42);
    wide.memory(atLeast64(1));
    CHECK(error3Of(wide) == std::nullopt);
    // The largest offset an i32 memory reaches.
    auto largest = voidFunctionOf({ 0x41, 0x00, 0x28, 0x02, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F, 0x1A });
    largest.memory(atLeast(1));
    CHECK(error3Of(largest) == std::nullopt);
}

TEST_CASE("Validator.memory64AddressType")
{
    auto const withMemory64 = [](std::vector<uint8_t> body) {
        auto builder = voidFunctionOf(std::move(body));
        builder.memory(atLeast64(1));
        return error3Of(builder);
    };
    // Loads and stores take the memory's address type.
    CHECK(withMemory64({ 0x41, 0x00, 0x28, 0x02, 0x00, 0x1A }) == ValidationErrorCode::TypeMismatch);
    CHECK(withMemory64({ 0x42, 0x00, 0x28, 0x02, 0x00, 0x1A }) == std::nullopt);
    CHECK(withMemory64({ 0x42, 0x00, 0x41, 0x00, 0x36, 0x02, 0x00 }) == std::nullopt);
    CHECK(withMemory64({ 0x41, 0x00, 0x41, 0x00, 0x36, 0x02, 0x00 }) == ValidationErrorCode::TypeMismatch);
    // A vector load too.
    CHECK(withMemory64({ 0x42, 0x00, 0xFD, 0x00, 0x04, 0x00, 0x1A }) == std::nullopt);
    // memory.size yields, and memory.grow takes and yields, an i64.
    CHECK(withMemory64({ 0x3F, 0x00, 0x50, 0x1A }) == std::nullopt);
    CHECK(withMemory64({ 0x3F, 0x00, 0x45, 0x1A }) == ValidationErrorCode::TypeMismatch);
    CHECK(withMemory64({ 0x42, 0x01, 0x40, 0x00, 0x50, 0x1A }) == std::nullopt);
    CHECK(withMemory64({ 0x41, 0x01, 0x40, 0x00, 0x1A }) == ValidationErrorCode::TypeMismatch);
    // memory.fill: [i64 destination, i32 value, i64 count].
    CHECK(withMemory64({ 0x42, 0x00, 0x41, 0x00, 0x42, 0x00, 0xFC, 0x0B, 0x00 }) == std::nullopt);
    CHECK(withMemory64({ 0x42, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0B, 0x00 })
          == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.memory64CopyAndInit")
{
    // Memory 0 takes i64 addresses, memory 1 i32 ones. Until the decoder reads multi-memory's memory
    // indices, a copy between them is the decoded copy 0 0 with its source moved to memory 1.
    auto const copy = [](std::vector<uint8_t> body, uint32_t destination, uint32_t source) {
        auto builder = voidFunctionOf(std::move(body));
        builder.memory(atLeast64(1)).memory(atLeast(1));
        auto const bytes = builder.build();
        auto module = decodeModule(bytes, FeatureSet::wasm3());
        REQUIRE(module.has_value());
        auto& instruction = module->code[0].body[3];
        REQUIRE(instruction.opcode == isoline::binary::Opcode::MemoryCopy);
        instruction.a = destination;
        instruction.b = source;
        auto const result = validateModule(*module, FeatureSet::wasm3());
        return result ? std::nullopt : std::optional { result.error().code };
    };
    // memory.copy 0 0: every operand an i64.
    CHECK(copy({ 0x42, 0x00, 0x42, 0x00, 0x42, 0x00, 0xFC, 0x0A, 0x00, 0x00 }, 0, 0) == std::nullopt);
    // memory.copy 0 1: an i64 destination, an i32 source, and an i32 count, the narrower of the two.
    CHECK(copy({ 0x42, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0A, 0x00, 0x00 }, 0, 1) == std::nullopt);
    CHECK(copy({ 0x42, 0x00, 0x41, 0x00, 0x42, 0x00, 0xFC, 0x0A, 0x00, 0x00 }, 0, 1)
          == ValidationErrorCode::TypeMismatch);
    // memory.copy 1 0: an i32 destination and an i64 source.
    CHECK(copy({ 0x41, 0x00, 0x42, 0x00, 0x41, 0x00, 0xFC, 0x0A, 0x00, 0x00 }, 1, 0) == std::nullopt);
    CHECK(copy({ 0x42, 0x00, 0x42, 0x00, 0x41, 0x00, 0xFC, 0x0A, 0x00, 0x00 }, 1, 0)
          == ValidationErrorCode::TypeMismatch);

    // memory.init 0 0: the destination by address type, the source and count i32.
    auto const init = [](std::vector<uint8_t> body) {
        auto builder = voidFunctionOf(std::move(body));
        builder.memory(atLeast64(1)).dataCount(1).data({ 0x01, 0x00 });
        return error3Of(builder);
    };
    CHECK(init({ 0x42, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x08, 0x00, 0x00 }) == std::nullopt);
    CHECK(init({ 0x42, 0x00, 0x41, 0x00, 0x42, 0x00, 0xFC, 0x08, 0x00, 0x00 })
          == ValidationErrorCode::TypeMismatch);
    CHECK(init({ 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x08, 0x00, 0x00 })
          == ValidationErrorCode::TypeMismatch);
    // An active data segment's offset is of its memory's address type.
    auto active = ModuleBuilder {};
    active.memory(atLeast64(1)).data({ 0x00, 0x42, 0x00, 0x0B, 0x00 });
    CHECK(error3Of(active) == std::nullopt);
    auto narrowOffset = ModuleBuilder {};
    narrowOffset.memory(atLeast64(1)).data({ 0x00, 0x41, 0x00, 0x0B, 0x00 });
    CHECK(error3Of(narrowOffset) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.table64AddressType")
{
    auto const table64 = TableType { .element = FuncRef, .limits = atLeast64(1) };
    auto const withTable64 = [&](std::vector<uint8_t> body) {
        auto builder = voidFunctionOf(std::move(body));
        builder.table(table64).table(TableType { .element = FuncRef, .limits = atLeast(1) });
        builder.element({ 0x01, 0x00, 0x00 });
        return error3Of(builder);
    };
    // table.get, table.set, table.size, table.grow, table.fill on the table64.
    CHECK(withTable64({ 0x42, 0x00, 0x25, 0x00, 0x1A }) == std::nullopt);
    CHECK(withTable64({ 0x41, 0x00, 0x25, 0x00, 0x1A }) == ValidationErrorCode::TypeMismatch);
    CHECK(withTable64({ 0x42, 0x00, 0xD0, 0x70, 0x26, 0x00 }) == std::nullopt);
    CHECK(withTable64({ 0xFC, 0x10, 0x00, 0x50, 0x1A }) == std::nullopt);
    CHECK(withTable64({ 0xD0, 0x70, 0x42, 0x01, 0xFC, 0x0F, 0x00, 0x50, 0x1A }) == std::nullopt);
    CHECK(withTable64({ 0xD0, 0x70, 0x41, 0x01, 0xFC, 0x0F, 0x00, 0x1A })
          == ValidationErrorCode::TypeMismatch);
    CHECK(withTable64({ 0x42, 0x00, 0xD0, 0x70, 0x42, 0x01, 0xFC, 0x11, 0x00 }) == std::nullopt);
    // table.copy 0 1: i64 destination, i32 source, i32 count; table.copy 0 0: all i64.
    CHECK(withTable64({ 0x42, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0E, 0x00, 0x01 }) == std::nullopt);
    CHECK(withTable64({ 0x42, 0x00, 0x42, 0x00, 0x42, 0x00, 0xFC, 0x0E, 0x00, 0x00 }) == std::nullopt);
    CHECK(withTable64({ 0x42, 0x00, 0x42, 0x00, 0x41, 0x00, 0xFC, 0x0E, 0x00, 0x00 })
          == ValidationErrorCode::TypeMismatch);
    // table.init 0 0: an i64 destination, an i32 source and count.
    CHECK(withTable64({ 0x42, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0C, 0x00, 0x00 }) == std::nullopt);
    // call_indirect through the table64 takes an i64 index.
    auto const call = [&](uint8_t constOpcode) {
        auto builder = voidFunctionOf({ constOpcode, 0x00, 0x11, 0x00, 0x00 });
        builder.table(table64);
        return error3Of(builder);
    };
    CHECK(call(0x42) == std::nullopt);
    CHECK(call(0x41) == ValidationErrorCode::TypeMismatch);
    // An active element segment's offset is of its table's address type (flags 0: table 0).
    auto active = ModuleBuilder {};
    active.type(FuncType {})
        .function(0, {}, {})
        .table(table64)
        .element({ 0x00, 0x42, 0x00, 0x0B, 0x01, 0x00 });
    CHECK(error3Of(active) == std::nullopt);
    auto narrowOffset = ModuleBuilder {};
    narrowOffset.type(FuncType {})
        .function(0, {}, {})
        .table(table64)
        .element({ 0x00, 0x41, 0x00, 0x0B, 0x01, 0x00 });
    CHECK(error3Of(narrowOffset) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.addressTypeBounds")
{
    using isoline::binary::maxPages;
    using isoline::binary::maxTableSize;
    using isoline::binary::MemoryType;
    CHECK(maxPages(MemoryType { .limits = atLeast(0) }) == 65'536);
    CHECK(maxPages(MemoryType { .limits = atLeast64(0) }) == uint64_t { 1 } << 48);
    CHECK(maxTableSize(TableType { .element = FuncRef, .limits = atLeast(0) }) == 0xFFFF'FFFF);
    CHECK(maxTableSize(TableType { .element = FuncRef, .limits = atLeast64(0) }) == ~uint64_t { 0 });

    auto const messageOf = [](ModuleBuilder const& builder) {
        auto const result = validated(builder, FeatureSet::wasm3());
        REQUIRE_FALSE(result.has_value());
        return specMessage(result.error());
    };
    auto memory = ModuleBuilder {};
    memory.memory(atLeast(65'537));
    CHECK(messageOf(memory) == "memory size must be at most 2^16 pages (4 GiB) for i32");
    auto memory64 = ModuleBuilder {};
    memory64.memory(atLeast64((uint64_t { 1 } << 48) + 1));
    CHECK(messageOf(memory64) == "memory size must be at most 2^48 pages (256 TiB) for i64");
    auto full64 = ModuleBuilder {};
    full64.memory(
        Limits { .min = 0, .max = uint64_t { 1 } << 48, .addressType = isoline::binary::AddressType::I64 });
    CHECK(error3Of(full64) == std::nullopt);
    // An i32 table's u64 bounds may pass 2^32-1 in the 3.0 grammar.
    auto table = ModuleBuilder {};
    table.table(TableType { .element = FuncRef, .limits = atLeast(uint64_t { 1 } << 32) });
    CHECK(messageOf(table) == "table size must be at most 2^32-1 for i32");
    auto table64 = ModuleBuilder {};
    table64.table(TableType { .element = FuncRef, .limits = atLeast64(~uint64_t { 0 }) });
    CHECK(error3Of(table64) == std::nullopt);
}

TEST_CASE("Validator.subjectOfAnErrorWithoutDetail")
{
    // A row without a detail spells its text alone, whatever subject an error carries; so does a type
    // mismatch that records no operands.
    CHECK(
        specMessage(ValidationError { ValidationErrorCode::InvalidResultArity, NoFunction, NoInstruction, 3 })
        == "invalid result arity");
    CHECK(specMessage(ValidationError { ValidationErrorCode::TypeMismatch, NoFunction, NoInstruction, 3 })
          == "type mismatch");
}

namespace
{

/// (ref $index): a non-null reference to the module's type @p index.
isoline::binary::ValueType refTo(uint32_t index)
{
    return isoline::binary::concreteRef(index, isoline::binary::Nullable::No);
}

/// (ref null $index): a nullable reference to the module's type @p index.
isoline::binary::ValueType refNullTo(uint32_t index)
{
    return isoline::binary::concreteRef(index, isoline::binary::Nullable::Yes);
}

/// (ref func): a non-null reference to any function.
constexpr auto NonNullFunc = isoline::binary::ValueType {
    .kind = isoline::binary::ValueKind::Ref,
    .nullable = isoline::binary::Nullable::No,
    .heap = { .kind = isoline::binary::AbstractHeapType::Func },
};

} // namespace

TEST_CASE("Validator.functionTypeSelfReference")
{
    auto const wasm3 = FeatureSet::wasm3();
    // With GC a type names the types of its own recursion group and those before it: a type names
    // itself.
    auto self = ModuleBuilder {};
    self.type(FuncType { .params = { refNullTo(0) }, .results = {} });
    CHECK(errorOf(self, wasm3) == std::nullopt);
    // Without GC a type names only the types before it: itself is an unknown type, as valid.ml says.
    auto const withoutGc = validated(self, wasm3.without(Feature::GarbageCollection));
    REQUIRE_FALSE(withoutGc.has_value());
    CHECK(withoutGc.error()
          == ValidationError { ValidationErrorCode::UnknownType, NoFunction, NoInstruction, 0 });
    auto forward = ModuleBuilder {};
    forward.type(FuncType { .params = {}, .results = { refTo(1) } }).type(FuncType {});
    CHECK(errorOf(forward, wasm3) == ValidationErrorCode::UnknownType);
    auto backward = ModuleBuilder {};
    backward.type(FuncType {}).type(FuncType { .params = {}, .results = { refTo(0) } });
    CHECK(errorOf(backward, wasm3) == std::nullopt);
}

TEST_CASE("Validator.unknownTypeInValueTypes")
{
    auto const wasm3 = FeatureSet::wasm3();
    auto const subjectOf = [&](ModuleBuilder const& builder) {
        auto const result = validated(builder, wasm3);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == ValidationErrorCode::UnknownType);
        return result.error().subject;
    };
    // A local, a block type, a typed select, ref.null.
    CHECK(subjectOf(functionOf(FuncType {}, {}, { refNullTo(3) })) == 3U);
    CHECK(subjectOf(voidFunctionOf({ 0x02, 0x63, 0x04, 0x00, 0x0B, 0x1A })) == 4U);
    CHECK(subjectOf(voidFunctionOf({ 0x00, 0x1C, 0x01, 0x63, 0x05, 0x1A })) == 5U);
    CHECK(subjectOf(voidFunctionOf({ 0xD0, 0x06, 0x1A })) == 6U);
    // A global, an imported global, a table, an imported table, an element segment.
    auto global = ModuleBuilder {};
    global.global(GlobalType { .type = refNullTo(7), .mutability = Mutability::Const }, { 0xD0, 0x07 });
    CHECK(subjectOf(global) == 7U);
    auto importedGlobal = ModuleBuilder {};
    importedGlobal.importGlobal(
        "m", "g", GlobalType { .type = refNullTo(8), .mutability = Mutability::Const });
    CHECK(subjectOf(importedGlobal) == 8U);
    auto table = ModuleBuilder {};
    table.table(TableType { .element = refNullTo(9), .limits = atLeast(1) });
    CHECK(subjectOf(table) == 9U);
    auto importedTable = ModuleBuilder {};
    importedTable.importTable("m", "t", TableType { .element = refNullTo(10), .limits = atLeast(1) });
    CHECK(subjectOf(importedTable) == 10U);
    auto segment = ModuleBuilder {};
    segment.element({ 0x05, 0x63, 0x0B, 0x00 }); // passive, (ref null 11), no items
    CHECK(subjectOf(segment) == 11U);
}

TEST_CASE("Validator.uninitializedLocal")
{
    auto const wasm3 = FeatureSet::wasm3();
    // local 0 is (ref func), which has no default; function 0 is exported, so ref.func may name it.
    auto const withLocal = [&](std::vector<uint8_t> body) {
        auto builder = functionOf(FuncType {}, std::move(body), { NonNullFunc });
        builder.exportFunction("f", 0);
        return errorOf(builder, wasm3);
    };
    auto const set = std::vector<uint8_t> { 0xD2, 0x00, 0x21, 0x00 }; // ref.func 0, local.set 0
    auto const get = std::vector<uint8_t> { 0x20, 0x00, 0x1A };       // local.get 0, drop
    auto const join = [](std::initializer_list<std::vector<uint8_t>> parts) {
        auto bytes = std::vector<uint8_t> {};
        for (auto const& part: parts)
            bytes.insert(bytes.end(), part.begin(), part.end());
        return bytes;
    };

    auto const unset = validated(functionOf(FuncType {}, get, { NonNullFunc }), wasm3);
    REQUIRE_FALSE(unset.has_value());
    CHECK(unset.error() == ValidationError { ValidationErrorCode::UninitializedLocal, 0, 0 });
    CHECK(specMessage(unset.error()) == "uninitialized local");
    CHECK(withLocal(join({ set, get })) == std::nullopt);
    // local.tee sets it too.
    CHECK(withLocal(join({ { 0xD2, 0x00, 0x22, 0x00, 0x1A }, get })) == std::nullopt);
    // A set in a block lasts to the block's end, and no further.
    CHECK(withLocal(join({ { 0x02, 0x40 }, set, get, { 0x0B } })) == std::nullopt);
    CHECK(withLocal(join({ { 0x02, 0x40 }, set, { 0x0B }, get })) == ValidationErrorCode::UninitializedLocal);
    CHECK(withLocal(join({ { 0x03, 0x40 }, set, { 0x0B }, get })) == ValidationErrorCode::UninitializedLocal);
    // A set before a block holds within it, and within the blocks nested in it.
    CHECK(withLocal(join({ set, { 0x02, 0x40, 0x02, 0x40 }, get, { 0x0B, 0x0B }, get })) == std::nullopt);
    // An if's then branch does not set it for the else branch, nor after the if.
    auto const inThen = join({ { 0x41, 0x01, 0x04, 0x40 }, set, { 0x05 }, get, { 0x0B } });
    CHECK(withLocal(inThen) == ValidationErrorCode::UninitializedLocal);
    CHECK(withLocal(join({ { 0x41, 0x01, 0x04, 0x40 }, set, { 0x05 }, set, { 0x0B }, get }))
          == ValidationErrorCode::UninitializedLocal);
    // Unreachable code is checked all the same.
    CHECK(withLocal(join({ { 0x00 }, get })) == ValidationErrorCode::UninitializedLocal);
    // Parameters and nullable locals are always set.
    CHECK(errorOf(functionOf(FuncType { .params = { NonNullFunc }, .results = {} }, get), wasm3)
          == std::nullopt);
    CHECK(errorOf(functionOf(FuncType {}, get, { refNullTo(0) }), wasm3) == std::nullopt);
}

TEST_CASE("Validator.uninitializedLocalAmongManyLocals")
{
    // 50 000 locals without a default cost one run, and setting the last leaves the others unset.
    auto const wasm3 = FeatureSet::wasm3();
    auto const last = encodeU32(49'999);
    auto body = std::vector<uint8_t> { 0xD2, 0x00, 0x21 };
    body.insert(body.end(), last.begin(), last.end());
    body.push_back(0x20);
    body.insert(body.end(), last.begin(), last.end());
    body.push_back(0x1A);
    auto valid = functionOf(FuncType {}, body, std::vector(50'000, NonNullFunc));
    valid.exportFunction("f", 0);
    CHECK(errorOf(valid, wasm3) == std::nullopt);
    body.insert(body.end(), { 0x20, 0x00, 0x1A });
    auto invalid = functionOf(FuncType {}, body, std::vector(50'000, NonNullFunc));
    invalid.exportFunction("f", 0);
    CHECK(errorOf(invalid, wasm3) == ValidationErrorCode::UninitializedLocal);
    // The state is per function: a later function starts with its locals unset again.
    auto twice = ModuleBuilder {};
    twice.type(FuncType {})
        .function(0, { NonNullFunc }, { 0xD2, 0x00, 0x21, 0x00, 0x20, 0x00, 0x1A })
        .function(0, { NonNullFunc }, { 0x20, 0x00, 0x1A })
        .exportFunction("f", 0);
    auto const result = validated(twice, wasm3);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == ValidationError { ValidationErrorCode::UninitializedLocal, 1, 0 });
}

TEST_CASE("Validator.refFuncIsTyped")
{
    auto const wasm3 = FeatureSet::wasm3();
    // Types 0 and 1 are equal; type 2 takes an i32. ref.func 0 is a (ref 0), so a (ref 1) too.
    auto const returning = [&](isoline::binary::ValueType result) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {})
            .type(FuncType {})
            .type(FuncType { .params = { I32 }, .results = {} })
            .type(FuncType { .params = {}, .results = { result } })
            .function(0, {}, {})
            .function(3, {}, { 0xD2, 0x00 })
            .exportFunction("f", 0);
        return errorOf(builder, wasm3);
    };
    CHECK(returning(refTo(0)) == std::nullopt);
    CHECK(returning(refTo(1)) == std::nullopt);
    CHECK(returning(refNullTo(1)) == std::nullopt);
    CHECK(returning(FuncRef) == std::nullopt);
    CHECK(returning(NonNullFunc) == std::nullopt);
    CHECK(returning(refTo(2)) == ValidationErrorCode::TypeMismatch);
    CHECK(returning(isoline::binary::ExternRef) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.subtypingAtEveryPop")
{
    auto const wasm3 = FeatureSet::wasm3();
    auto const passes = [&](isoline::binary::ValueType from, isoline::binary::ValueType to) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {})
            .type(FuncType { .params = { from }, .results = { to } })
            .function(1, {}, { 0x20, 0x00 });
        return errorOf(builder, wasm3);
    };
    CHECK(passes(refNullTo(0), FuncRef) == std::nullopt);
    CHECK(passes(refTo(0), refNullTo(0)) == std::nullopt);
    CHECK(passes(FuncRef, refNullTo(0)) == ValidationErrorCode::TypeMismatch);
    CHECK(passes(refNullTo(0), refTo(0)) == ValidationErrorCode::TypeMismatch);

    // A call's arguments, a global.set, a branch's operands, an if without else.
    auto calls = ModuleBuilder {};
    calls.type(FuncType {})
        .type(FuncType { .params = { FuncRef }, .results = {} })
        .type(FuncType { .params = { refTo(0) }, .results = {} })
        .function(1, {}, {})
        .function(2, {}, { 0x20, 0x00, 0x10, 0x00 }) // call 0 with a (ref 0) for a funcref
        .global(GlobalType { .type = FuncRef, .mutability = Mutability::Var }, { 0xD0, 0x70 })
        .function(2, {}, { 0x20, 0x00, 0x24, 0x00 }); // global.set 0
    CHECK(errorOf(calls, wasm3) == std::nullopt);
    auto branch = ModuleBuilder {};
    branch.type(FuncType {})
        .type(FuncType { .params = { refTo(0) }, .results = { FuncRef } })
        .type(FuncType { .params = { refTo(0) }, .results = { refNullTo(0) } })
        // block (result funcref) local.get 0 br 0 end
        .function(1, {}, { 0x02, 0x70, 0x20, 0x00, 0x0C, 0x00, 0x0B })
        // local.get 0 i32.const 1 if (type 2) end: the absent else passes (ref 0) on as (ref null 0)
        .function(1, {}, { 0x20, 0x00, 0x41, 0x01, 0x04, 0x02, 0x0B });
    CHECK(errorOf(branch, wasm3) == std::nullopt);
}

TEST_CASE("Validator.tablesOfTypedReferences")
{
    auto const wasm3 = FeatureSet::wasm3();
    auto const tableWith = [&](isoline::binary::ValueType element, std::optional<std::vector<uint8_t>> init) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).function(0, {}, {}).exportFunction("f", 0);
        if (init)
            builder.table(TableType { .element = element, .limits = atLeast(1) }, *init);
        else
            builder.table(TableType { .element = element, .limits = atLeast(1) });
        return errorOf(builder, wasm3);
    };
    // A table of non-null references needs an initializer, whose value its slots start with.
    CHECK(tableWith(NonNullFunc, std::nullopt) == ValidationErrorCode::TypeMismatch);
    CHECK(tableWith(refTo(0), std::nullopt) == ValidationErrorCode::TypeMismatch);
    CHECK(tableWith(NonNullFunc, std::vector<uint8_t> { 0xD2, 0x00 }) == std::nullopt);
    CHECK(tableWith(refTo(0), std::vector<uint8_t> { 0xD2, 0x00 }) == std::nullopt);
    CHECK(tableWith(refNullTo(0), std::nullopt) == std::nullopt);
    CHECK(tableWith(refTo(0), std::vector<uint8_t> { 0xD0, 0x00 }) == ValidationErrorCode::TypeMismatch);
    CHECK(tableWith(FuncRef, std::vector<uint8_t> { 0xD0, 0x6F }) == ValidationErrorCode::TypeMismatch);
    CHECK(tableWith(FuncRef, std::vector<uint8_t> { 0x41, 0x00 }) == ValidationErrorCode::TypeMismatch);
    CHECK(tableWith(FuncRef, std::vector<uint8_t> { 0x01 })
          == ValidationErrorCode::ConstantExpressionRequired);

    // call_indirect takes any table of function references; an element segment of (ref func) items
    // fills a funcref table.
    auto typed = ModuleBuilder {};
    typed.type(FuncType {})
        .table(TableType { .element = refNullTo(0), .limits = atLeast(1) })
        .table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .function(0, {}, { 0x41, 0x00, 0x11, 0x00, 0x00 })
        .element({ 0x06, 0x01, 0x41, 0x00, 0x0B, 0x64, 0x70, 0x01, 0xD2, 0x00, 0x0B }); // table 1
    CHECK(errorOf(typed, wasm3) == std::nullopt);
    // table.copy from a (ref null 0) table to a funcref one, not back.
    auto copy = ModuleBuilder {};
    copy.type(FuncType {})
        .table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .table(TableType { .element = refNullTo(0), .limits = atLeast(1) })
        .function(0, {}, { 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0E, 0x00, 0x01 });
    CHECK(errorOf(copy, wasm3) == std::nullopt);
    auto copyBack = ModuleBuilder {};
    copyBack.type(FuncType {})
        .table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .table(TableType { .element = refNullTo(0), .limits = atLeast(1) })
        .function(0, {}, { 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xFC, 0x0E, 0x01, 0x00 });
    CHECK(errorOf(copyBack, wasm3) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.functionIndicesAreNonNullFuncRefs")
{
    auto const wasm3 = FeatureSet::wasm3();
    // spec elem.wast: a segment of function indices fills a table of (ref func), as table.init from
    // it does; a ref.func in a table initializer declares its function for the bodies.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .table(TableType { .element = NonNullFunc, .limits = atLeast(1) }, { 0xD2, 0x00 })
        .element({ 0x00, 0x41, 0x00, 0x0B, 0x01, 0x00 }) // active, table 0, func 0
        .element({ 0x01, 0x00, 0x01, 0x00 })             // passive, elemkind func, func 0
        .function(0, {}, { 0x41, 0x00, 0x41, 0x00, 0x41, 0x01, 0xFC, 0x0C, 0x01, 0x00 }) // table.init 1 0
        .function(0, {}, { 0xD2, 0x00, 0x1A });                                          // ref.func 0
    CHECK(errorOf(builder, wasm3) == std::nullopt);
    // An expression segment of flag 4 is a funcref one, which no (ref func) table takes.
    auto nullable = ModuleBuilder {};
    nullable.type(FuncType {})
        .table(TableType { .element = NonNullFunc, .limits = atLeast(1) }, { 0xD2, 0x00 })
        .element({ 0x04, 0x41, 0x00, 0x0B, 0x01, 0xD2, 0x00, 0x0B })
        .function(0, {}, {});
    CHECK(errorOf(nullable, wasm3) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.tablesBeforeGlobals")
{
    // As 3.0's check_module: a module with an invalid table and an invalid global reports the table.
    auto builder = ModuleBuilder {};
    builder.table(TableType { .element = NonNullFunc, .limits = atLeast(1) })
        .global(GlobalType { .type = I32, .mutability = Mutability::Const }, { 0x01 });
    CHECK(errorOf(builder, FeatureSet::wasm3()) == ValidationErrorCode::TypeMismatch);
    auto globalOnly = ModuleBuilder {};
    globalOnly.global(GlobalType { .type = I32, .mutability = Mutability::Const }, { 0x01 });
    CHECK(errorOf(globalOnly, FeatureSet::wasm3()) == ValidationErrorCode::ConstantExpressionRequired);
}

namespace
{

/// A module whose type 0 is [] -> [i32], type 1 [i32] -> [] and type 2 @p type, and whose one
/// function, of type 2, has @p locals and the body @p body, validated under WebAssembly 3.0.
std::optional<ValidationErrorCode> typedReferenceCheck(FuncType const& type,
                                                       std::vector<uint8_t> body,
                                                       std::vector<isoline::binary::ValueType> locals = {})
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = {}, .results = { I32 } })
        .type(FuncType { .params = { I32 }, .results = {} })
        .type(type)
        .function(2, std::move(locals), std::move(body));
    return errorOf(builder, FeatureSet::wasm3());
}

} // namespace

TEST_CASE("Validator.brOnNonNullNeedsRefLabel")
{
    // br_on_non_null 0 in a block whose label carries @p label, on a (ref null 0) parameter.
    auto const branching = [](uint8_t label) {
        return typedReferenceCheck(FuncType { .params = { refNullTo(0) }, .results = {} },
                                   { 0x02, label, 0x20, 0x00, 0xD6, 0x00, 0x00, 0x0B, 0x1A });
    };
    CHECK(branching(0x7F) == ValidationErrorCode::TypeMismatch); // i32
    CHECK(branching(0x6F) == ValidationErrorCode::TypeMismatch); // externref
    CHECK(branching(0x70) == std::nullopt);                      // funcref, a supertype of (ref 0)
    // A label with no types has no last one to carry the reference.
    CHECK(typedReferenceCheck(FuncType { .params = { refNullTo(0) }, .results = {} },
                              { 0x02, 0x40, 0x20, 0x00, 0xD6, 0x00, 0x00, 0x0B })
          == ValidationErrorCode::TypeMismatch);
    // (ref 0) exactly: block (result (ref 0)) local.get 0 br_on_non_null 0 unreachable end drop.
    CHECK(typedReferenceCheck(FuncType { .params = { refNullTo(0) }, .results = {} },
                              { 0x02, 0x64, 0x00, 0x20, 0x00, 0xD6, 0x00, 0x00, 0x0B, 0x1A })
          == std::nullopt);
    // Unreachable code still needs a reference label: the bottom operand is a (ref bot).
    CHECK(typedReferenceCheck(FuncType {}, { 0x02, 0x7F, 0x00, 0xD6, 0x00, 0x00, 0x0B, 0x1A })
          == ValidationErrorCode::TypeMismatch);
    CHECK(typedReferenceCheck(FuncType {}, { 0x02, 0x6F, 0x00, 0xD6, 0x00, 0x00, 0x0B, 0x1A })
          == std::nullopt);
    // It falls through with the label's other types, the reference consumed.
    CHECK(typedReferenceCheck(FuncType { .params = { refNullTo(0) }, .results = {} },
                              { 0x02, 0x70, 0x20, 0x00, 0xD6, 0x00, 0x1A, 0x00, 0x0B, 0x1A })
          == ValidationErrorCode::TypeMismatch);
    CHECK(typedReferenceCheck(FuncType { .params = { I32 }, .results = {} }, { 0x20, 0x00, 0xD6, 0x00 })
          == ValidationErrorCode::TypeMismatch); // the label is the body's, which carries nothing
    CHECK(typedReferenceCheck(FuncType { .params = { refNullTo(0) }, .results = {} },
                              { 0x20, 0x00, 0xD6, 0x01 })
          == ValidationErrorCode::UnknownLabel);
}

TEST_CASE("Validator.callRef")
{
    // call_ref 0 calls a [] -> [i32] through a (ref null 0).
    auto const calling = [](isoline::binary::ValueType operand, std::vector<uint8_t> call = { 0x14, 0x00 }) {
        auto body = std::vector<uint8_t> { 0x20, 0x00 };
        body.insert(body.end(), call.begin(), call.end());
        return typedReferenceCheck(FuncType { .params = { operand }, .results = { I32 } }, std::move(body));
    };
    CHECK(calling(refNullTo(0)) == std::nullopt);
    CHECK(calling(refTo(0)) == std::nullopt);
    CHECK(calling(refNullTo(1)) == ValidationErrorCode::TypeMismatch); // type 1 takes a parameter
    CHECK(calling(FuncRef) == ValidationErrorCode::TypeMismatch);      // not known to be a (ref null 0)
    CHECK(calling(I32) == ValidationErrorCode::TypeMismatch);
    CHECK(calling(refNullTo(0), { 0x14, 0x03 }) == ValidationErrorCode::UnknownType);
    // Its parameters below the reference, its results pushed.
    CHECK(typedReferenceCheck(FuncType { .params = { I32, refNullTo(1) }, .results = { I32 } },
                              { 0x20, 0x00, 0x20, 0x01, 0x14, 0x01, 0x1A, 0x41, 0x00 })
          == ValidationErrorCode::TypeMismatch); // type 1 returns nothing to drop
    CHECK(typedReferenceCheck(FuncType { .params = { I32, refNullTo(1) }, .results = {} },
                              { 0x20, 0x00, 0x20, 0x01, 0x14, 0x01 })
          == std::nullopt);
    CHECK(typedReferenceCheck(FuncType { .params = { I32, refNullTo(1) }, .results = {} },
                              { 0x20, 0x01, 0x14, 0x01 })
          == ValidationErrorCode::TypeMismatch); // no i32 argument
    // In unreachable code the operands are bottom, but the results are still typed.
    CHECK(calling(I32, { 0x00, 0x14, 0x00 }) == std::nullopt);
    CHECK(typedReferenceCheck(FuncType { .params = {}, .results = { I64 } }, { 0x00, 0x14, 0x00 })
          == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.refAsNonNull")
{
    auto const converting = [](isoline::binary::ValueType operand, isoline::binary::ValueType result) {
        return typedReferenceCheck(FuncType { .params = { operand }, .results = { result } },
                                   { 0x20, 0x00, 0xD4 });
    };
    CHECK(converting(refNullTo(0), refTo(0)) == std::nullopt);
    CHECK(converting(FuncRef, NonNullFunc) == std::nullopt);
    CHECK(converting(refNullTo(0), NonNullFunc) == std::nullopt);
    CHECK(converting(refNullTo(0), I32) == ValidationErrorCode::TypeMismatch);
    CHECK(converting(I32, I32) == ValidationErrorCode::TypeMismatch);
    CHECK(typedReferenceCheck(FuncType {}, { 0xD4, 0x1A })
          == ValidationErrorCode::TypeMismatch); // nothing to pop
    // On the polymorphic stack it yields a (ref bot): any reference, but no number.
    CHECK(typedReferenceCheck(FuncType { .params = {}, .results = { refTo(0) } }, { 0x00, 0xD4 })
          == std::nullopt);
    CHECK(typedReferenceCheck(FuncType { .params = {}, .results = { isoline::binary::ExternRef } },
                              { 0x00, 0xD4 })
          == std::nullopt);
    CHECK(typedReferenceCheck(FuncType {}, { 0x00, 0xD4, 0x8B, 0x1A }) == ValidationErrorCode::TypeMismatch);
    CHECK(typedReferenceCheck(FuncType {}, { 0x00, 0xD4, 0x1B, 0x1A }) == ValidationErrorCode::TypeMismatch);
    // A non-defaultable local set from it is initialized.
    CHECK(typedReferenceCheck(FuncType { .params = { refNullTo(0) }, .results = { I32 } },
                              { 0x20, 0x00, 0xD4, 0x21, 0x01, 0x20, 0x01, 0x14, 0x00 },
                              { refTo(0) })
          == std::nullopt);
}

TEST_CASE("Validator.brOnNull")
{
    // block (result i32) i32.const 1 local.get 0 br_on_null 0 <then> end
    auto const branching = [](isoline::binary::ValueType operand, std::vector<uint8_t> then) {
        auto body = std::vector<uint8_t> { 0x02, 0x7F, 0x41, 0x01, 0x20, 0x00, 0xD5, 0x00 };
        body.insert(body.end(), then.begin(), then.end());
        body.push_back(0x0B);
        return typedReferenceCheck(FuncType { .params = { operand }, .results = { I32 } }, std::move(body));
    };
    // The reference falls through non-null, above the label's operands.
    CHECK(branching(refNullTo(0), { 0x14, 0x00, 0x6A }) == std::nullopt);
    CHECK(branching(FuncRef, { 0x1A }) == std::nullopt);
    CHECK(branching(isoline::binary::ExternRef, { 0x1A }) == std::nullopt);
    CHECK(branching(refNullTo(0), {}) == ValidationErrorCode::TypeMismatch);
    CHECK(branching(I32, { 0x1A }) == ValidationErrorCode::TypeMismatch);
    // The branch carries the label's types.
    CHECK(typedReferenceCheck(FuncType { .params = { refNullTo(0) }, .results = { I32 } },
                              { 0x02, 0x7F, 0x20, 0x00, 0xD5, 0x00, 0x14, 0x00, 0x0B })
          == ValidationErrorCode::TypeMismatch);
    // Its non-null result is a (ref 0), which a non-defaultable local takes.
    CHECK(typedReferenceCheck(FuncType { .params = { refNullTo(0) }, .results = {} },
                              { 0x20, 0x00, 0xD5, 0x00, 0x21, 0x01 },
                              { refTo(0) })
          == std::nullopt);
    // In unreachable code: a (ref bot) falls through, which is no number.
    CHECK(typedReferenceCheck(FuncType {}, { 0x00, 0xD5, 0x00, 0x1A }) == std::nullopt);
    CHECK(typedReferenceCheck(FuncType {}, { 0x00, 0xD5, 0x00, 0x8B, 0x1A })
          == ValidationErrorCode::TypeMismatch);
    CHECK(typedReferenceCheck(FuncType {}, { 0x00, 0xD5, 0x01 }) == ValidationErrorCode::UnknownLabel);
}

TEST_CASE("Validator.branchOnNullErrorOrder")
{
    // The first error is the reference interpreter's. br_on_null peeks: an empty stack is a (ref bot),
    // so an unknown label fails first, and only a top that is no reference fails before the label.
    CHECK(typedReferenceCheck(FuncType {}, { 0xD5, 0x05 }) == ValidationErrorCode::UnknownLabel);
    CHECK(typedReferenceCheck(FuncType {}, { 0x41, 0x00, 0xD5, 0x05 }) == ValidationErrorCode::TypeMismatch);
    CHECK(typedReferenceCheck(FuncType {}, { 0xD5, 0x00 }) == ValidationErrorCode::TypeMismatch);
    // br_on_non_null looks its label up before it touches the stack.
    CHECK(typedReferenceCheck(FuncType {}, { 0x41, 0x00, 0xD6, 0x05 }) == ValidationErrorCode::UnknownLabel);
    CHECK(typedReferenceCheck(FuncType {}, { 0xD6, 0x05 }) == ValidationErrorCode::UnknownLabel);
    // ref.as_non_null on an empty stack fails at its pop.
    CHECK(typedReferenceCheck(FuncType {}, { 0xD4, 0x1A }) == ValidationErrorCode::TypeMismatch);
    // An Unknown operand on the stack, an untyped select's in unreachable code, is a (ref bot) too.
    CHECK(typedReferenceCheck(FuncType {}, { 0x00, 0x1B, 0xD4, 0x1A }) == std::nullopt);
    CHECK(typedReferenceCheck(FuncType {}, { 0x00, 0x1B, 0xD4, 0x8B, 0x1A })
          == ValidationErrorCode::TypeMismatch);
    CHECK(typedReferenceCheck(FuncType {}, { 0x00, 0x1B, 0xD5, 0x00, 0x8B, 0x1A })
          == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.returnCallResultMismatch")
{
    using isoline::binary::ValueType;
    // Function 0, of results @p caller, tail-calls function 1, of params @p params and results @p callee.
    auto const tailCalling = [](std::vector<ValueType> callee,
                                std::vector<ValueType> caller = { I32 },
                                std::vector<uint8_t> body = { 0x12, 0x01 },
                                std::vector<ValueType> params = {}) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = {}, .results = std::move(caller) })
            .type(FuncType { .params = std::move(params), .results = std::move(callee) })
            .function(0, {}, std::move(body))
            .function(1, {}, { 0x00 });
        return errorOf(builder, FeatureSet::wasm3());
    };
    CHECK(tailCalling({ I32 }) == std::nullopt);
    CHECK(tailCalling({ I64 }) == ValidationErrorCode::TypeMismatch);
    CHECK(tailCalling({}) == ValidationErrorCode::TypeMismatch);
    CHECK(tailCalling({ I32, I32 }) == ValidationErrorCode::TypeMismatch);
    CHECK(tailCalling({}, {}) == std::nullopt);
    // The callee's results need only be subtypes of the caller's.
    CHECK(tailCalling({ NonNullFunc }, { FuncRef }) == std::nullopt);
    CHECK(tailCalling({ FuncRef }, { NonNullFunc }) == ValidationErrorCode::TypeMismatch);
    // The arguments are popped, and the stack is polymorphic afterwards: anything may follow.
    CHECK(tailCalling({ I32 }, { I32 }, { 0x41, 0x05, 0x12, 0x01 }, { I32 }) == std::nullopt);
    CHECK(tailCalling({ I32 }, { I32 }, { 0x12, 0x01 }, { I32 }) == ValidationErrorCode::TypeMismatch);
    CHECK(tailCalling({ I32 }, { I32 }, { 0x12, 0x01, 0x1A, 0x42, 0x00, 0x1A }) == std::nullopt);
    CHECK(tailCalling({ I32 }, { I32 }, { 0x12, 0x07 }) == ValidationErrorCode::UnknownFunction);

    // return_call_indirect: as call_indirect, then the same result check.
    auto const indirect = [](std::vector<ValueType> callee, ValueType element = FuncRef) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = {}, .results = { I32 } })
            .type(FuncType { .params = {}, .results = std::move(callee) })
            .table(TableType { .element = element, .limits = atLeast(1) })
            .function(0, {}, { 0x41, 0x00, 0x13, 0x01, 0x00 });
        return errorOf(builder, FeatureSet::wasm3());
    };
    CHECK(indirect({ I32 }) == std::nullopt);
    CHECK(indirect({ I64 }) == ValidationErrorCode::TypeMismatch);
    CHECK(indirect({ I32 }, isoline::binary::ExternRef) == ValidationErrorCode::TypeMismatch);

    // return_call_ref: as call_ref, then the same result check. Type 0 is [] -> [i32].
    CHECK(typedReferenceCheck(FuncType { .params = { refNullTo(0) }, .results = { I32 } },
                              { 0x20, 0x00, 0x15, 0x00 })
          == std::nullopt);
    CHECK(typedReferenceCheck(FuncType { .params = { refNullTo(0) }, .results = { I64 } },
                              { 0x20, 0x00, 0x15, 0x00 })
          == ValidationErrorCode::TypeMismatch);
    CHECK(typedReferenceCheck(FuncType { .params = { FuncRef }, .results = { I32 } },
                              { 0x20, 0x00, 0x15, 0x00 })
          == ValidationErrorCode::TypeMismatch);
    CHECK(typedReferenceCheck(FuncType { .params = {}, .results = { I32 } }, { 0x15, 0x09 })
          == ValidationErrorCode::UnknownType);
}

TEST_CASE("Validator.disabledProposalIsNamed")
{
    // Each module is invalid without one proposal, refused as the spec's validator without it refuses
    // it, and names the proposal; the spec's message comes first.
    auto twoMemories = ModuleBuilder {};
    twoMemories.memory(atLeast(1)).memory(atLeast(1));
    auto twoTables = ModuleBuilder {};
    twoTables.table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .table(TableType { .element = FuncRef, .limits = atLeast(1) });
    auto twoResults = ModuleBuilder {};
    twoResults.type(FuncType { .params = {}, .results = { I32, I32 } });
    auto constantSum = ModuleBuilder {};
    constantSum.global(GlobalType { .type = I32, .mutability = Mutability::Const },
                       { 0x41, 0x01, 0x41, 0x02, 0x6A });
    auto notConstant = ModuleBuilder {};
    notConstant.global(GlobalType { .type = I32, .mutability = Mutability::Const }, { 0x41, 0x01, 0x1A });
    struct Row
    {
        std::string_view name;
        ModuleBuilder const& module;
        FeatureSet features;
        ValidationErrorCode code;
        std::optional<Feature> disabled;
    };
    auto const rows = std::to_array<Row>({
        { "two memories",
          twoMemories,
          FeatureSet::wasm2(),
          ValidationErrorCode::MultipleMemories,
          Feature::MultiMemory },
        { "two tables",
          twoTables,
          FeatureSet::none(),
          ValidationErrorCode::MultipleTables,
          Feature::ReferenceTypes },
        { "two results",
          twoResults,
          FeatureSet::none(),
          ValidationErrorCode::InvalidResultArity,
          Feature::MultiValue },
        { "constant i32.add",
          constantSum,
          FeatureSet::wasm2(),
          ValidationErrorCode::ConstantExpressionRequired,
          Feature::ExtendedConst },
        { "constant drop",
          notConstant,
          FeatureSet::wasm3(),
          ValidationErrorCode::ConstantExpressionRequired,
          std::nullopt },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const result = validated(row.module, row.features);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == row.code);
        CHECK(result.error().disabled == row.disabled);
        CHECK(specMessage(result.error()).starts_with(specMessage(row.code)));
    }
    auto const twoMemoriesRefused = validated(twoMemories, FeatureSet::wasm2());
    REQUIRE_FALSE(twoMemoriesRefused.has_value());
    CHECK(specMessage(twoMemoriesRefused.error()) == "multiple memories (multi-memory not enabled)");
}

namespace
{

/// A case of a branch typed in place: a body, and what validating it reports.
struct BranchRow
{
    std::string_view name;     ///< What the row pins.
    std::vector<uint8_t> body; ///< The instructions, inside the shape the test wraps them in.
    std::optional<ValidationErrorCode> expected; ///< nullopt when valid.
};

/// f32.const 0.
constexpr auto F32Const = std::array<uint8_t, 5> { 0x43, 0x00, 0x00, 0x00, 0x00 };

/// @p parts, one after another.
std::vector<uint8_t> concat(std::initializer_list<std::span<uint8_t const>> parts)
{
    auto bytes = std::vector<uint8_t> {};
    for (auto const part: parts)
        bytes.insert(bytes.end(), part.begin(), part.end());
    return bytes;
}

/// A module of one function [] -> [] whose body is block (type 1) @p inner end drop drop drop, type 1
/// being [] -> [i32 i64 f32].
ModuleBuilder threeResultBlockOf(std::vector<uint8_t> const& inner)
{
    auto body = std::vector<uint8_t> { 0x02, 0x01 };
    body.insert(body.end(), inner.begin(), inner.end());
    body.insert(body.end(), { 0x0B, 0x1A, 0x1A, 0x1A });
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = {}, .results = { I32, I64, F32 } })
        .function(0, {}, std::move(body));
    return builder;
}

} // namespace

TEST_CASE("Validator.branchesCheckTheirOperandsInPlace")
{
    auto const i32 = std::array<uint8_t, 2> { 0x41, 0x00 };
    auto const i64 = std::array<uint8_t, 2> { 0x42, 0x00 };
    auto const brIf = std::array<uint8_t, 4> { 0x41, 0x00, 0x0D, 0x00 }; // i32.const 0; br_if 0
    auto const unreachable = std::array<uint8_t, 1> { 0x00 };
    auto const rows = std::vector<BranchRow> {
        { "all three operands", concat({ i32, i64, F32Const, brIf }), std::nullopt },
        { "the deepest operand mismatches",
          concat({ i64, i64, F32Const, brIf }),
          ValidationErrorCode::TypeMismatch },
        { "the top operand mismatches", concat({ i32, i64, i64, brIf }), ValidationErrorCode::TypeMismatch },
        { "a reachable frame holds too few",
          concat({ i64, F32Const, brIf }),
          ValidationErrorCode::TypeMismatch },
        { "polymorphic: one present, the top type", concat({ unreachable, F32Const, brIf }), std::nullopt },
        { "polymorphic: one present, the deepest type",
          concat({ unreachable, i32, brIf }),
          ValidationErrorCode::TypeMismatch },
        { "polymorphic: two present", concat({ unreachable, i64, F32Const, brIf }), std::nullopt },
        { "polymorphic: two present, the deeper mismatches",
          concat({ unreachable, i32, F32Const, brIf }),
          ValidationErrorCode::TypeMismatch },
        { "polymorphic: none present", concat({ unreachable, brIf }), std::nullopt },
        // The types the branch supplies below the present operands are the label's, not Unknown: under the
        // f32 lies an i64, which i64.eqz takes and i32.eqz does not.
        { "supplied types are typed",
          concat({ unreachable, F32Const, brIf, std::array<uint8_t, 4> { 0x1A, 0x50, 0x1A, 0x1A } }),
          std::nullopt },
        { "supplied types are not Unknown",
          concat({ unreachable, F32Const, brIf, std::array<uint8_t, 4> { 0x1A, 0x45, 0x1A, 0x1A } }),
          ValidationErrorCode::TypeMismatch },
        // A second br_if to the same label sees what replaced the first one's operands.
        { "a replaced operand is checked again",
          concat({ i32,
                   i64,
                   F32Const,
                   brIf,
                   std::array<uint8_t, 1> { 0x1A },
                   i64,
                   brIf,
                   std::array<uint8_t, 1> { 0x1A },
                   F32Const }),
          ValidationErrorCode::TypeMismatch },
        { "an operand put back is checked again",
          concat({ i32, i64, F32Const, brIf, std::array<uint8_t, 1> { 0x1A }, F32Const, brIf }),
          std::nullopt },
        // br and return check in place too, an unreachable frame supplying what is missing.
        { "br: polymorphic, the top type",
          concat({ unreachable, F32Const, std::array<uint8_t, 2> { 0x0C, 0x00 } }),
          std::nullopt },
        { "br: polymorphic, the deepest type",
          concat({ unreachable, i32, std::array<uint8_t, 2> { 0x0C, 0x00 } }),
          ValidationErrorCode::TypeMismatch },
    };
    for (auto const& row: rows)
    {
        INFO(row.name);
        CHECK(errorOf(threeResultBlockOf(row.body), FeatureSet::wasm3()) == row.expected);
    }
}

TEST_CASE("Validator.branchesCheckInPlaceAcrossFrames")
{
    // block (result i32) i32.const 0 i32.const 0 br_if 0 <inner> end drop.
    auto const afterBrIf = [](std::vector<uint8_t> const& inner) {
        auto body = std::vector<uint8_t> { 0x02, 0x7F, 0x41, 0x00, 0x41, 0x00, 0x0D, 0x00 };
        body.insert(body.end(), inner.begin(), inner.end());
        body.insert(body.end(), { 0x0B, 0x1A });
        return errorOf(voidFunctionOf(std::move(body)), FeatureSet::wasm3());
    };
    // A block opened above the branch's operands hides them from a br_if to the outer label.
    CHECK(afterBrIf({ 0x02, 0x40, 0x41, 0x00, 0x0D, 0x01, 0x0B }) == ValidationErrorCode::TypeMismatch);
    CHECK(afterBrIf({ 0x02, 0x40, 0x41, 0x07, 0x41, 0x00, 0x0D, 0x01, 0x1A, 0x0B }) == std::nullopt);
    // One closed again leaves them as they were.
    CHECK(afterBrIf({ 0x02, 0x40, 0x0B, 0x41, 0x00, 0x0D, 0x00 }) == std::nullopt);
    // Dropped and replaced by an f32, the operand is checked again (and the f32 replaced by an i32 for the
    // block's end).
    CHECK(afterBrIf({ 0x1A, 0x43, 0x00, 0x00, 0x00, 0x00, 0x41, 0x00, 0x0D, 0x00, 0x1A, 0x41, 0x00 })
          == ValidationErrorCode::TypeMismatch);
    // A return checks the function's results in place: [] -> [i32 i64] after unreachable.
    auto const returning = [](std::vector<uint8_t> body) {
        return errorOf(functionOf(FuncType { .params = {}, .results = { I32, I64 } }, std::move(body)),
                       FeatureSet::wasm3());
    };
    CHECK(returning({ 0x00, 0x42, 0x00, 0x0F }) == std::nullopt);
    CHECK(returning({ 0x00, 0x41, 0x00, 0x0F }) == ValidationErrorCode::TypeMismatch);
    CHECK(returning({ 0x41, 0x00, 0x0F }) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.brIfLeavesItsLabelTypes")
{
    // block (result (ref null 0)) local.get 0 i32.const 0 br_if 0 <then> local.set 1 local.get 0 end, the
    // param a (ref 0) and local 1 a (ref 0): br_if leaves the label's (ref null 0), which the
    // non-nullable local takes only through ref.as_non_null.
    auto const branching = [](std::vector<uint8_t> const& then) {
        auto body = std::vector<uint8_t> { 0x02, 0x63, 0x00, 0x20, 0x00, 0x41, 0x00, 0x0D, 0x00 };
        body.insert(body.end(), then.begin(), then.end());
        body.insert(body.end(), { 0x21, 0x01, 0x20, 0x00, 0x0B });
        return typedReferenceCheck(
            FuncType { .params = { refTo(0) }, .results = { refNullTo(0) } }, body, { refTo(0) });
    };
    CHECK(branching({}) == ValidationErrorCode::TypeMismatch);
    CHECK(branching({ 0xD4 }) == std::nullopt);
    // br_on_non_null leaves the label's types but its last, the same span cut short, at the height a br_if
    // to the same label then sees: the br_if must check the whole list, not take the shorter one's check
    // for it. block (type 2) i32.const 7 ref.null func br_on_non_null 0 <operand> i32.const 0 br_if 0
    // <after> end, type 2 being [] -> [i32 funcref].
    auto const afterNonNull = [](std::vector<uint8_t> const& operand, std::vector<uint8_t> const& after) {
        auto body = std::vector<uint8_t> { 0x02, 0x02, 0x41, 0x07, 0xD0, 0x70, 0xD6, 0x00 };
        body.insert(body.end(), operand.begin(), operand.end());
        body.insert(body.end(), { 0x41, 0x00, 0x0D, 0x00 });
        body.insert(body.end(), after.begin(), after.end());
        body.push_back(0x0B);
        return typedReferenceCheck(FuncType { .params = {}, .results = { I32, FuncRef } }, body);
    };
    CHECK(afterNonNull({ 0xD0, 0x70 }, {}) == std::nullopt);
    CHECK(afterNonNull({}, { 0xD0, 0x70 }) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.recordedTopGuards")
{
    // The top a br_if leaves is remembered with its label's type list and height. Each body below
    // would pass if one of the guards on that memory were missing, and fails at its second branch.
    auto const firstError = [](ModuleBuilder const& builder) {
        auto const result = validated(builder, FeatureSet::wasm3());
        REQUIRE_FALSE(result.has_value());
        return result.error();
    };
    // Another label's type list, of the same length, at the same height: block (result i32) block
    // (result i64) i64.const 0 i32.const 0 br_if 0 i32.const 0 br_if 1 end drop i32.const 0 end drop.
    CHECK(firstError(voidFunctionOf({ 0x02, 0x7F, 0x02, 0x7E, 0x42, 0x00, 0x41, 0x00, 0x0D, 0x00,
                                      0x41, 0x00, 0x0D, 0x01, 0x0B, 0x1A, 0x41, 0x00, 0x0B, 0x1A }))
          == ValidationError { ValidationErrorCode::TypeMismatch, 0, 6 });
    // The same label, the stack grown past the remembered top: block (result i32) i32.const 0 i32.const 0
    // br_if 0 f32.const 0 i32.const 0 br_if 0 drop end drop.
    CHECK(firstError(voidFunctionOf({ 0x02, 0x7F, 0x41, 0x00, 0x41, 0x00, 0x0D, 0x00, 0x43, 0x00,
                                      0x00, 0x00, 0x00, 0x41, 0x00, 0x0D, 0x00, 0x1A, 0x0B, 0x1A }))
          == ValidationError { ValidationErrorCode::TypeMismatch, 0, 6 });
    // A shorter list of the same label (br_on_non_null's), at the height the br_if sees.
    auto shorter = ModuleBuilder {};
    shorter.type(FuncType { .params = {}, .results = { I32, FuncRef } })
        .function(
            0,
            {},
            { 0x02, 0x00, 0x41, 0x07, 0xD0, 0x70, 0xD6, 0x00, 0x41, 0x00, 0x0D, 0x00, 0xD0, 0x70, 0x0B });
    CHECK(firstError(shorter) == ValidationError { ValidationErrorCode::TypeMismatch, 0, 5 });
    // The same, over an f32 that fills the longer list's first slot: block (type 0) f32.const 0 i32.const 7
    // ref.null func br_on_non_null 0 i32.const 0 br_if 0 drop drop i32.const 0 ref.null func end.
    auto overShorter = ModuleBuilder {};
    overShorter.type(FuncType { .params = {}, .results = { I32, FuncRef } })
        .function(0, {}, { 0x02, 0x00, 0x43, 0x00, 0x00, 0x00, 0x00, 0x41, 0x07, 0xD0, 0x70, 0xD6,
                           0x00, 0x41, 0x00, 0x0D, 0x00, 0x1A, 0x1A, 0x41, 0x00, 0xD0, 0x70, 0x0B });
    CHECK(firstError(overShorter) == ValidationError { ValidationErrorCode::TypeMismatch, 0, 6 });
    // return checks the function's results, not the innermost label's: [] -> [i32] with block (result i64)
    // i64.const 0 return end drop i32.const 0.
    CHECK(firstError(i32FunctionOf({ 0x02, 0x7E, 0x42, 0x00, 0x0F, 0x0B, 0x1A, 0x41, 0x00 }))
          == ValidationError { ValidationErrorCode::TypeMismatch, 0, 2 });
}

TEST_CASE("Validator.brTableChecksEveryLabelInPlace")
{
    // block (result i32) block (result i64) <operand> i32.const 0 br_table <labels> end drop i32.const 0
    // end drop: label 0 carries an i64, label 1 an i32, label 7 is unknown.
    auto const tabled = [](std::vector<uint8_t> const& operand, std::vector<uint8_t> const& labels) {
        auto body = std::vector<uint8_t> { 0x02, 0x7F, 0x02, 0x7E };
        body.insert(body.end(), operand.begin(), operand.end());
        body.insert(body.end(), { 0x41, 0x00, 0x0E });
        body.insert(body.end(), labels.begin(), labels.end());
        body.insert(body.end(), { 0x0B, 0x1A, 0x41, 0x00, 0x0B, 0x1A });
        return validated(voidFunctionOf(std::move(body)), FeatureSet::wasm3());
    };
    auto const tabledError = [&](std::vector<uint8_t> const& operand,
                                 std::vector<uint8_t> const& labels) -> std::optional<ValidationErrorCode> {
        auto const result = tabled(operand, labels);
        if (result)
            return std::nullopt;
        return result.error().code;
    };
    auto const i64 = std::vector<uint8_t> { 0x42, 0x00 };
    // Labels of one arity and different types: the i32 label after an i64 one is checked, its own types.
    auto const mixed = tabled(i64, { 0x02, 0x00, 0x01, 0x00 });
    REQUIRE_FALSE(mixed.has_value());
    CHECK(mixed.error() == ValidationError { ValidationErrorCode::TypeMismatch, 0, 4 });
    CHECK(specMessage(mixed.error()) == "type mismatch");
    CHECK(tabled(i64, { 0x02, 0x00, 0x00, 0x00 }).has_value());
    // The default label is checked last, after labels of another type passed.
    CHECK(tabledError(i64, { 0x02, 0x00, 0x00, 0x01 }) == ValidationErrorCode::TypeMismatch);
    // In label order: a mismatch before an unknown label, an unknown label before a mismatch.
    CHECK(tabledError(i64, { 0x02, 0x01, 0x07, 0x00 }) == ValidationErrorCode::TypeMismatch);
    CHECK(tabledError(i64, { 0x02, 0x07, 0x01, 0x00 }) == ValidationErrorCode::UnknownLabel);
    // An Unknown operand suits both, however the labels alternate.
    CHECK(tabled({ 0x00 }, { 0x04, 0x00, 0x01, 0x00, 0x01, 0x00 }).has_value());
    // Each br_table checks its labels itself: block (result i64) block i64.const 0 i32.const 0 br_table 1 1
    // end <operand> i32.const 0 br_table 0 0 end drop, a second br_table to the first one's label.
    auto const twice = [](std::vector<uint8_t> const& operand) {
        auto body = std::vector<uint8_t> { 0x02, 0x7E, 0x02, 0x40, 0x42, 0x00, 0x41,
                                           0x00, 0x0E, 0x01, 0x01, 0x01, 0x0B };
        body.insert(body.end(), operand.begin(), operand.end());
        body.insert(body.end(), { 0x41, 0x00, 0x0E, 0x01, 0x00, 0x00, 0x0B, 0x1A });
        return errorOf(voidFunctionOf(std::move(body)), FeatureSet::wasm3());
    };
    CHECK(twice(i64) == std::nullopt);
    CHECK(twice({ 0x41, 0x00 }) == ValidationErrorCode::TypeMismatch);
}

namespace
{

/// Counts the type comparisons a validation makes.
class ComparisonCounter final: public isoline::validate::IValidationObserver
{
  public:
    void typeCompared() noexcept override { ++_comparisons; }

    /// @return The comparisons counted so far.
    [[nodiscard]] uint64_t comparisons() const noexcept { return _comparisons; }

  private:
    uint64_t _comparisons = 0;
};

/// How many type comparisons validating @p bytes makes; fails the test when it is not valid.
uint64_t comparisonsOf(std::vector<std::byte> const& bytes)
{
    auto const features = FeatureSet::wasm3();
    auto const module = decodeModule(bytes, features, DecodeLimits {});
    REQUIRE(module.has_value());
    auto counter = ComparisonCounter {};
    auto const shape = validateModule(*module, features, DecodeLimits {}, counter);
    REQUIRE(shape.has_value());
    return counter.comparisons();
}

} // namespace

TEST_CASE("Validator.branchCostIsLinear")
{
    // The deterministic half of the memory suite's [branch-cost] timing: branches to labels of a thousand
    // operands cost type comparisons linear in the branches, not in the branches times their arity.
    // Popping and pushing each label's operands made these 10^7 and 4 * 10^7.
    constexpr auto Arity = uint64_t { 1000 };

    // 10'000 br_ifs to one label: its operands are checked once, and each condition once.
    constexpr auto BrIfs = uint64_t { 10'000 };
    auto const brIfs = comparisonsOf(isoline::validate::testing::brIfsToWideLabel(Arity, BrIfs));
    CAPTURE(brIfs);
    CHECK(brIfs >= BrIfs + Arity); // every condition, and the label's operands at least once
    CHECK(brIfs <= BrIfs + (2 * Arity));

    // 4 br_tables of 10'000 labels over 100 blocks sharing one type: per br_table, its block's params and
    // results, its condition, and its labels' two type lists (the blocks' and the function's) once each.
    constexpr auto Tables = uint64_t { 4 };
    constexpr auto Labels = uint64_t { 10'000 };
    auto const tables = comparisonsOf(isoline::validate::testing::wideBrTables(Arity, 100, Labels, Tables));
    CAPTURE(tables);
    constexpr auto PerTable = (4 * Arity) + 1;
    constexpr auto Blocks = uint64_t { 102 }; // the 100 blocks, the function, and one to spare
    CHECK(tables >= Tables * (1 + Arity));    // per br_table, its condition and at least one label list
    CHECK(tables <= (Tables * PerTable) + (Blocks * 2 * Arity));
}

namespace
{

/// @p builder's module decoded, with a struct type appended to its type section in a group of its own:
/// what GC's decoding will produce, which no module decodes to yet.
isoline::binary::Module withStructType(ModuleBuilder const& builder, FeatureSet const& features)
{
    auto const bytes = builder.build();
    auto decoded = decodeModule(bytes, features);
    REQUIRE(decoded.has_value());
    auto const index = static_cast<uint32_t>(decoded->types.size());
    decoded->types.push_back(isoline::binary::SubType { .composite = isoline::binary::StructType {} });
    decoded->recursionGroups.push_back(isoline::binary::RecursionGroup { .first = index, .count = 1 });
    return std::move(*decoded);
}

} // namespace

TEST_CASE("Validator.structTypesAreSkippedWhereAnyTypeMay")
{
    // A struct type where no function type is required: the type section, multi-value's result scan
    // and canonicalization visit it, and the module is valid.
    for (auto const& features: { FeatureSet::wasm3(), FeatureSet::wasm2().without(Feature::MultiValue) })
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).function(0, {}, {});
        auto const module = withStructType(builder, features);
        CHECK(validateModule(module, features).has_value());
    }
    // Its fields may name the types of its own group and those before it, no type past its group.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {});
    auto module = withStructType(builder, FeatureSet::wasm3());
    auto& structure = std::get<isoline::binary::StructType>(module.types[1].composite);
    structure.fields.push_back(isoline::binary::FieldType {
        .storage = { .packed = isoline::binary::PackedType::None,
                     .value = isoline::binary::concreteRef(2, isoline::binary::Nullable::Yes) },
        .mutability = Mutability::Var });
    auto const forward = validateModule(module, FeatureSet::wasm3());
    REQUIRE_FALSE(forward.has_value());
    CHECK(forward.error()
          == ValidationError { ValidationErrorCode::UnknownType, NoFunction, NoInstruction, 2 });
    // The first index it may not see is the one named, though a field it may see follows it.
    structure.fields.push_back(isoline::binary::FieldType {
        .storage = { .packed = isoline::binary::PackedType::None,
                     .value = isoline::binary::concreteRef(0, isoline::binary::Nullable::Yes) },
        .mutability = Mutability::Var });
    auto const followed = validateModule(module, FeatureSet::wasm3());
    REQUIRE_FALSE(followed.has_value());
    CHECK(followed.error()
          == ValidationError { ValidationErrorCode::UnknownType, NoFunction, NoInstruction, 2 });
}

TEST_CASE("Validator.nonFunctionTypeIsRefused")
{
    // Every place that takes a type index requires a function type: given the struct type at index 1, each
    // is refused with valid.ml's non-function type, never a failed check.
    auto const features = FeatureSet::wasm3();
    auto const refusal = [&](isoline::binary::Module const& module) {
        auto const result = validateModule(module, features);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == ValidationErrorCode::NonFunctionType);
        CHECK(result.error().subject == 1);
        return result.error();
    };

    SECTION("function")
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).function(0, {}, {});
        auto module = withStructType(builder, features);
        module.functions[0] = 1;
        CHECK(specMessage(refusal(module)) == "non-function type 1");
    }
    SECTION("imported function")
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).importFunction("m", "f", 0);
        auto module = withStructType(builder, features);
        module.imports[0].typeIndex = 1;
        std::ignore = refusal(module);
    }
    SECTION("tag")
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).tag(0);
        auto module = withStructType(builder, features);
        module.tags[0].typeIndex = 1;
        std::ignore = refusal(module);
    }
    SECTION("instructions")
    {
        // block (type 1), call_indirect 1 0, return_call_indirect 1 0, call_ref 1, return_call_ref 1.
        for (auto const& body: std::to_array<std::vector<uint8_t>>({
                 { 0x02, 0x01, 0x0B },
                 { 0x41, 0x00, 0x11, 0x01, 0x00 },
                 { 0x41, 0x00, 0x13, 0x01, 0x00 },
                 { 0x14, 0x01 },
                 { 0x15, 0x01 },
             }))
        {
            CAPTURE(body);
            auto builder = ModuleBuilder {};
            builder.type(FuncType {})
                .table(TableType { .element = FuncRef, .limits = atLeast(1) })
                .function(0, {}, body);
            auto const error = refusal(withStructType(builder, features));
            CHECK(error.function == 0);
        }
    }
}

TEST_CASE("Validator.recursionGroupReferencesValidate")
{
    auto const features = FeatureSet::wasm3();
    // (type $l (struct (field (ref null $l)))): a type naming itself, in its group of one.
    auto selfNamed = ModuleBuilder {};
    selfNamed.typeEntry({ 0x5F, 0x01, 0x63, 0x00, 0x00 });
    CHECK(validated(selfNamed, features).has_value());
    // (rec (type $a (struct (field (ref $b)))) (type $b (array (ref null $a)))): forward and back.
    auto group = ModuleBuilder {};
    group.typeEntry({ 0x4E, 0x02, 0x5F, 0x01, 0x64, 0x01, 0x00, 0x5E, 0x63, 0x00, 0x00 });
    CHECK(validated(group, features).has_value());

    auto const refusal = [&](ModuleBuilder const& builder) {
        auto const result = validated(builder, features);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == ValidationErrorCode::UnknownType);
        CHECK(result.error().function == NoFunction);
        return result.error().subject;
    };
    // (type (struct (field (ref 1)))) (type (struct)): type 1 lies past the first's group.
    auto pastGroup = ModuleBuilder {};
    pastGroup.typeEntry({ 0x5F, 0x01, 0x64, 0x01, 0x00 }).typeEntry({ 0x5F, 0x00 });
    CHECK(refusal(pastGroup) == 1);
    // A supertype past its group is unknown: (type (sub 1 (struct))) (type (struct)).
    auto pastGroupSupertype = ModuleBuilder {};
    pastGroupSupertype.typeEntry({ 0x50, 0x01, 0x01, 0x5F, 0x00 }).typeEntry({ 0x5F, 0x00 });
    CHECK(refusal(pastGroupSupertype) == 1);
}

TEST_CASE("Validator.subtypeDeclarationsAreChecked")
{
    auto const features = FeatureSet::wasm3();
    auto const refusal = [&](ModuleBuilder const& builder, DecodeLimits const& limits = {}) {
        auto const result = validated(builder, features, limits);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().function == NoFunction);
        return result.error();
    };
    // A supertype names only the types before its own, within its group too: (rec (type (sub 1
    // (struct))) (type (sub (struct)))), and (type (sub 0 (struct))). valid.ml: "forward use of type".
    auto forwardSupertype = ModuleBuilder {};
    forwardSupertype.typeEntry({ 0x4E, 0x02, 0x50, 0x01, 0x01, 0x5F, 0x00, 0x50, 0x00, 0x5F, 0x00 });
    auto const forward = refusal(forwardSupertype);
    CHECK(forward.code == ValidationErrorCode::ForwardSupertype);
    CHECK(forward.subject == 1U);
    CHECK(specMessage(forward) == "forward use of type 1");
    auto ownSupertype = ModuleBuilder {};
    ownSupertype.typeEntry({ 0x50, 0x01, 0x00, 0x5F, 0x00 });
    CHECK(refusal(ownSupertype).code == ValidationErrorCode::ForwardSupertype);
    // A second supertype is refused, whatever it names: (type (sub (struct))) (type (sub 0 0 (struct))),
    // and one naming no type at all.
    for (auto const second: { uint8_t { 0x00 }, uint8_t { 0x05 } })
    {
        CAPTURE(second);
        auto furtherSupertype = ModuleBuilder {};
        furtherSupertype.typeEntry({ 0x50, 0x00, 0x5F, 0x00 })
            .typeEntry({ 0x50, 0x02, 0x00, second, 0x5F, 0x00 });
        auto const multiple = refusal(furtherSupertype);
        CHECK(multiple.code == ValidationErrorCode::MultipleSupertypes);
        CHECK(specMessage(multiple) == "multiple supertypes");
    }
    // A final supertype: (type (struct)) (type (sub 0 (struct))), worded as valid.ml's check_subtype_sub.
    auto finalSupertype = ModuleBuilder {};
    finalSupertype.typeEntry({ 0x5F, 0x00 }).typeEntry({ 0x50, 0x01, 0x00, 0x5F, 0x00 });
    auto const sealed = refusal(finalSupertype);
    CHECK(sealed.code == ValidationErrorCode::FinalSupertype);
    CHECK(specMessage(sealed) == "sub type 1 has final super type 0");
    // Another composite kind: (type (sub (struct))) (type (sub 0 (array i32))).
    auto otherKind = ModuleBuilder {};
    otherKind.typeEntry({ 0x50, 0x00, 0x5F, 0x00 }).typeEntry({ 0x50, 0x01, 0x00, 0x5E, 0x7F, 0x00 });
    auto const mismatch = refusal(otherKind);
    CHECK(mismatch.code == ValidationErrorCode::SubtypeMismatch);
    CHECK(mismatch.subject == 1U);
    CHECK(mismatch.supertype == 0U);
    // The suite asserts "sub type 1 does not match super type" (gc/type-subtyping.wast).
    CHECK(specMessage(mismatch) == "sub type 1 does not match super type 0");
    // A field naming a later type of its group, compared by declared subtyping: (rec (type $a (sub
    // (struct (field (ref null $c))))) (type $b (sub $a (struct (field (ref null $d))))) (type $c (sub
    // (struct))) (type $d (sub $c (struct)))): $b's field narrows $a's, as $d lies below $c.
    auto laterField = ModuleBuilder {};
    laterField.typeEntry({ 0x4E, 0x04, 0x50, 0x00, 0x5F, 0x01, 0x63, 0x02, 0x00, 0x50, 0x01, 0x00, 0x5F,
                           0x01, 0x63, 0x03, 0x00, 0x50, 0x00, 0x5F, 0x00, 0x50, 0x01, 0x02, 0x5F, 0x00 });
    CHECK(validated(laterField, features).has_value());

    // A chain of types, each (sub <previous> (struct)): 64 types reach depth 63, accepted; 65 are refused.
    auto const chainOf = [](uint32_t count) {
        auto builder = ModuleBuilder {};
        builder.typeEntry({ 0x50, 0x00, 0x5F, 0x00 });
        for (auto const index: std::views::iota(uint32_t { 1 }, count))
            builder.typeEntry({ 0x50, 0x01, static_cast<uint8_t>(index - 1), 0x5F, 0x00 });
        return builder;
    };
    CHECK(validated(chainOf(64), features).has_value());
    auto const tooDeep = refusal(chainOf(65));
    CHECK(tooDeep.code == ValidationErrorCode::SubtypeHierarchyTooDeep);
    CHECK(specMessage(tooDeep) == "sub type hierarchy too deep");
    CHECK(isImplementationLimit(tooDeep.code));
    // The limit is DecodeLimits::maxSubtypeDepth's, which an embedder may lower, never raise: past the
    // ceiling it counts as 63 (D10).
    auto lowered = DecodeLimits {};
    lowered.maxSubtypeDepth = 10;
    CHECK(validated(chainOf(11), features, lowered).has_value());
    CHECK(refusal(chainOf(12), lowered).code == ValidationErrorCode::SubtypeHierarchyTooDeep);
    auto raised = DecodeLimits {};
    raised.maxSubtypeDepth = 64;
    CHECK(refusal(chainOf(65), raised).code == ValidationErrorCode::SubtypeHierarchyTooDeep);
    raised.maxSubtypeDepth = std::numeric_limits<uint32_t>::max();
    CHECK(refusal(chainOf(65), raised).code == ValidationErrorCode::SubtypeHierarchyTooDeep);
    CHECK(validated(chainOf(64), features, raised).has_value());

    // Every depth is checked before any declaration: in (rec A B t0 … t64), with A (sub (struct (field (ref
    // t0)))) and B (sub A (struct (field (ref t64)))), B's field compares t64 with t0 by a walk that stops at
    // the limit, so it would read as a mismatch; t64's depth is the fault.
    auto entry = std::vector<uint8_t> { 0x4E, 67, 0x50, 0x00, 0x5F, 0x01, 0x64, 0x02, 0x00 };
    entry.insert(entry.end(), { 0x50, 0x01, 0x00, 0x5F, 0x01, 0x64, 0xC2, 0x00, 0x00 });
    entry.insert(entry.end(), { 0x50, 0x00, 0x5F, 0x00 });
    for (auto const index: std::views::iota(uint8_t { 3 }, uint8_t { 67 }))
        entry.insert(entry.end(), { 0x50, 0x01, static_cast<uint8_t>(index - 1), 0x5F, 0x00 });
    auto deepField = ModuleBuilder {};
    deepField.typeEntry(entry);
    CHECK(refusal(deepField).code == ValidationErrorCode::SubtypeHierarchyTooDeep);
}

TEST_CASE("Contract.ValidationError.subtypeDeclarationNamesItsSupertype", "[.contract]")
{
    // A sub type declaration error names both of its types (Subtyping.cpp's declarationError()); one naming
    // only the sub type is refused rather than worded short of its supertype.
    isoline::runtime::testing::endAtContractViolation();
    std::ignore =
        specMessage(ValidationError { ValidationErrorCode::SubtypeMismatch, NoFunction, NoInstruction, 3 });
    FAIL("SURVIVED: a sub type declaration error without its supertype was worded");
}

TEST_CASE("Validator.functionTypesNameEveryCompositeKind")
{
    // A function type may name a struct or array type, of its own recursion group or of those before it,
    // as concrete types have their hierarchy by composite kind.
    auto const features = FeatureSet::wasm3();
    auto const outcome = [&](ModuleBuilder const& builder) -> std::optional<ValidationErrorCode> {
        auto const result = validated(builder, features);
        if (result)
            return std::nullopt;
        CHECK(result.error().function == NoFunction);
        return result.error().code;
    };
    // (type $s (struct)) (type (func (param (ref null $s)))): a struct type.
    auto namesStruct = ModuleBuilder {};
    namesStruct.typeEntry({ 0x5F, 0x00 }).typeEntry({ 0x60, 0x01, 0x63, 0x00, 0x00 });
    CHECK_FALSE(outcome(namesStruct).has_value());
    // (rec (type (func (result (ref 1)))) (type (array i32))): an array type of its own group.
    auto namesArraySibling = ModuleBuilder {};
    namesArraySibling.typeEntry({ 0x4E, 0x02, 0x60, 0x00, 0x01, 0x64, 0x01, 0x5E, 0x7F, 0x00 });
    CHECK_FALSE(outcome(namesArraySibling).has_value());
    // (type $f (func (param (ref null $f)))): itself, which the store interns with its group.
    auto namesItself = ModuleBuilder {};
    namesItself.typeEntry({ 0x60, 0x01, 0x63, 0x00, 0x00 });
    CHECK_FALSE(outcome(namesItself).has_value());
    // (rec (type (func (result (ref 1)))) (type (func))): a later type of its group.
    auto namesSibling = ModuleBuilder {};
    namesSibling.typeEntry({ 0x4E, 0x02, 0x60, 0x00, 0x01, 0x64, 0x01, 0x60, 0x00, 0x00 });
    CHECK_FALSE(outcome(namesSibling).has_value());
    // (type $g (func)) (type (func (param (ref $g)))) (type (struct (field (ref null $g)))): valid.
    auto namesEarlierFunction = ModuleBuilder {};
    namesEarlierFunction.type(FuncType {})
        .typeEntry({ 0x60, 0x01, 0x64, 0x00, 0x00 })
        .typeEntry({ 0x5F, 0x01, 0x63, 0x00, 0x00 });
    CHECK_FALSE(outcome(namesEarlierFunction).has_value());
}

namespace
{

/// GC's tests' types, by index: 0 (struct (field (mut i8)) (field i32) (field (mut i64))); 1 (array (mut
/// i8)); 2 (array (mut i32)); 3 (array i32); 4 (array (mut funcref)); 5 (struct (field (ref 0))); 6 (array
/// (mut (ref 0))); 7 (func); 8 (sub (struct)); 9 (sub 8 (struct)); 10 (array (mut (ref null 8))); 11 (array
/// (mut (ref null 9))).
constexpr auto GarbageCollectionTypeCount = uint32_t { 12 };

/// A module of GC's tests' types, one function of @p type with @p locals whose body is @p body, one passive
/// data segment of 4 bytes, and two passive element segments: 0 of funcref, 1 of (ref null 0).
ModuleBuilder garbageCollectionModule(FuncType const& type,
                                      std::vector<uint8_t> body,
                                      std::vector<isoline::binary::ValueType> locals = {})
{
    auto builder = ModuleBuilder {};
    builder.typeEntry({ 0x5F, 0x03, 0x78, 0x01, 0x7F, 0x00, 0x7E, 0x01 })
        .typeEntry({ 0x5E, 0x78, 0x01 })
        .typeEntry({ 0x5E, 0x7F, 0x01 })
        .typeEntry({ 0x5E, 0x7F, 0x00 })
        .typeEntry({ 0x5E, 0x70, 0x01 })
        .typeEntry({ 0x5F, 0x01, 0x64, 0x00, 0x00 })
        .typeEntry({ 0x5E, 0x64, 0x00, 0x01 })
        .typeEntry({ 0x60, 0x00, 0x00 })
        .typeEntry({ 0x50, 0x00, 0x5F, 0x00 })
        .typeEntry({ 0x50, 0x01, 0x08, 0x5F, 0x00 })
        .typeEntry({ 0x5E, 0x63, 0x08, 0x01 })
        .typeEntry({ 0x5E, 0x63, 0x09, 0x01 })
        .type(type)
        .function(GarbageCollectionTypeCount, std::move(locals), std::move(body))
        .element({ 0x05, 0x70, 0x01, 0xD0, 0x70, 0x0B })
        .element({ 0x05, 0x63, 0x00, 0x01, 0xD0, 0x00, 0x0B })
        .dataCount(1)
        .data({ 0x01, 0x04, 0x01, 0x02, 0x03, 0x04 });
    return builder;
}

/// The error validating garbageCollectionModule() under WebAssembly 3.0 reports, or nullopt when it is valid:
/// validated for an engine that runs garbage collection (the reference interpreter's row), as the default,
/// UnrunnableProposals, refuses a valid body's GC instruction as unsupported.
std::optional<ValidationErrorCode> garbageCollectionErrorOf(
    FuncType const& type, std::vector<uint8_t> body, std::vector<isoline::binary::ValueType> locals = {})
{
    auto const bytes = garbageCollectionModule(type, std::move(body), std::move(locals)).build();
    auto const module = decodeModule(bytes, FeatureSet::wasm3());
    REQUIRE(module.has_value());
    auto const result = validateModule(*module,
                                       FeatureSet::wasm3(),
                                       DecodeLimits {},
                                       isoline::validate::BodyOrder::InSectionOrder,
                                       FeatureSet::none());
    if (result)
        return std::nullopt;
    return result.error().code;
}

/// The bytes of GC instruction @p code (0xFB @p code) and its @p immediates, each below 128.
std::vector<uint8_t> gcInstruction(uint8_t code, std::initializer_list<uint8_t> immediates = {})
{
    auto bytes = std::vector<uint8_t> { 0xFB, code };
    bytes.insert(bytes.end(), immediates);
    return bytes;
}

/// @p parts, one after the other.
std::vector<uint8_t> joined(std::initializer_list<std::vector<uint8_t>> parts)
{
    auto bytes = std::vector<uint8_t> {};
    for (auto const& part: parts)
        bytes.insert(bytes.end(), part.begin(), part.end());
    return bytes;
}

/// A reference to the type @p index names.
isoline::binary::ValueType concrete(uint32_t index, isoline::binary::Nullable nullable)
{
    return isoline::binary::concreteRef(index, nullable);
}

/// A reference to the abstract heap @p kind.
isoline::binary::ValueType abstract(isoline::binary::AbstractHeapType kind,
                                    isoline::binary::Nullable nullable)
{
    return isoline::binary::ValueType { .kind = isoline::binary::ValueKind::Ref,
                                        .nullable = nullable,
                                        .heap = { .kind = kind } };
}

using isoline::binary::AbstractHeapType;
using isoline::binary::Nullable;

} // namespace

TEST_CASE("Validator.structGetOnPackedRefused")
{
    // Field 0 of type 0 is an i8, field 1 an i32: struct.get reads only the unpacked one, the extending
    // forms only the packed one. The same for arrays: type 1 is of i8, type 2 of i32.
    auto const readStruct = [](std::vector<uint8_t> const& read) {
        return garbageCollectionErrorOf(
            FuncType { .params = { concrete(0, Nullable::Yes) }, .results = { I32 } },
            joined({ { 0x20, 0x00 }, read }));
    };
    CHECK(readStruct(gcInstruction(0x02, { 0x00, 0x00 })) == ValidationErrorCode::PackedField);
    CHECK(readStruct(gcInstruction(0x03, { 0x00, 0x00 })) == std::nullopt);
    CHECK(readStruct(gcInstruction(0x04, { 0x00, 0x00 })) == std::nullopt);
    CHECK(readStruct(gcInstruction(0x02, { 0x00, 0x01 })) == std::nullopt);
    CHECK(readStruct(gcInstruction(0x03, { 0x00, 0x01 })) == ValidationErrorCode::UnpackedField);
    CHECK(readStruct(gcInstruction(0x04, { 0x00, 0x01 })) == ValidationErrorCode::UnpackedField);
    CHECK(readStruct(gcInstruction(0x02, { 0x00, 0x03 })) == ValidationErrorCode::UnknownField);
    // An array type where a struct type is required, and an operand of the wrong type.
    CHECK(readStruct(gcInstruction(0x02, { 0x02, 0x00 })) == ValidationErrorCode::NonStructType);
    CHECK(readStruct(gcInstruction(0x02, { 0x05, 0x00 })) == ValidationErrorCode::TypeMismatch);

    auto const readArray = [](uint8_t type, uint8_t code) {
        return garbageCollectionErrorOf(
            FuncType { .params = { concrete(type, Nullable::Yes) }, .results = { I32 } },
            joined({ { 0x20, 0x00, 0x41, 0x00 }, gcInstruction(code, { type }) }));
    };
    CHECK(readArray(1, 0x0B) == ValidationErrorCode::PackedArray);
    CHECK(readArray(1, 0x0C) == std::nullopt);
    CHECK(readArray(1, 0x0D) == std::nullopt);
    CHECK(readArray(2, 0x0B) == std::nullopt);
    CHECK(readArray(2, 0x0C) == ValidationErrorCode::UnpackedArray);
    CHECK(readArray(0, 0x0B) == ValidationErrorCode::NonArrayType);

    // The subject of an unknown field is its index.
    auto const unknown = validated(
        garbageCollectionModule(FuncType { .params = { concrete(0, Nullable::Yes) }, .results = { I32 } },
                                joined({ { 0x20, 0x00 }, gcInstruction(0x02, { 0x00, 0x07 }) })),
        FeatureSet::wasm3());
    REQUIRE_FALSE(unknown.has_value());
    CHECK(specMessage(unknown.error()) == "unknown field 7");
}

TEST_CASE("Validator.structSetImmutableRefused")
{
    // struct.set writes a mutable field only: field 0 (mut i8) takes an i32, field 2 (mut i64) an i64,
    // field 1 is immutable.
    auto const write = [](std::vector<uint8_t> const& value, uint8_t field) {
        return garbageCollectionErrorOf(
            FuncType { .params = { concrete(0, Nullable::Yes) }, .results = {} },
            joined({ { 0x20, 0x00 }, value, gcInstruction(0x05, { 0x00, field }) }));
    };
    CHECK(write({ 0x41, 0x07 }, 0) == std::nullopt);
    CHECK(write({ 0x42, 0x07 }, 2) == std::nullopt);
    CHECK(write({ 0x41, 0x07 }, 1) == ValidationErrorCode::ImmutableField);
    CHECK(write({ 0x42, 0x07 }, 0) == ValidationErrorCode::TypeMismatch);
    CHECK(write({ 0x41, 0x07 }, 3) == ValidationErrorCode::UnknownField);
    // array.set, array.fill and array.init_* write a mutable array only: type 3 is (array i32).
    auto const writeArray = [](uint8_t type, std::vector<uint8_t> const& instruction) {
        return garbageCollectionErrorOf(
            FuncType { .params = { concrete(type, Nullable::Yes) }, .results = {} },
            joined({ { 0x20, 0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00 }, instruction }));
    };
    CHECK(writeArray(2, gcInstruction(0x0E, { 0x02 }))
          == ValidationErrorCode::TypeMismatch); // one i32 too many
    CHECK(writeArray(2, gcInstruction(0x10, { 0x02 })) == std::nullopt);
    CHECK(writeArray(3, gcInstruction(0x10, { 0x03 })) == ValidationErrorCode::ImmutableArray);
    CHECK(writeArray(2, gcInstruction(0x12, { 0x02, 0x00 })) == std::nullopt);
    CHECK(writeArray(3, gcInstruction(0x12, { 0x03, 0x00 })) == ValidationErrorCode::ImmutableArray);
    CHECK(writeArray(4, gcInstruction(0x13, { 0x04, 0x00 })) == std::nullopt);
    auto const set = [](uint8_t type) {
        return garbageCollectionErrorOf(
            FuncType { .params = { concrete(type, Nullable::Yes) }, .results = {} },
            joined({ { 0x20, 0x00, 0x41, 0x00, 0x41, 0x00 }, gcInstruction(0x0E, { type }) }));
    };
    CHECK(set(2) == std::nullopt);
    CHECK(set(3) == ValidationErrorCode::ImmutableArray);
}

TEST_CASE("Validator.structNewDefaultNeedsDefaultableFields")
{
    auto const make = [](std::vector<uint8_t> const& body) {
        return garbageCollectionErrorOf(FuncType {}, joined({ body, { 0x1A } }));
    };
    // Type 0's fields all have defaults; type 5's one field is a (ref 0), which has none.
    CHECK(make(gcInstruction(0x01, { 0x00 })) == std::nullopt);
    CHECK(make(gcInstruction(0x01, { 0x05 })) == ValidationErrorCode::NonDefaultableField);
    // struct.new takes every field's value, the last on top, an i8 as an i32.
    CHECK(make(joined({ { 0x41, 0x01, 0x41, 0x02, 0x42, 0x03 }, gcInstruction(0x00, { 0x00 }) }))
          == std::nullopt);
    CHECK(make(joined({ { 0x41, 0x01, 0x42, 0x03, 0x41, 0x02 }, gcInstruction(0x00, { 0x00 }) }))
          == ValidationErrorCode::TypeMismatch);
    CHECK(make(joined({ gcInstruction(0x01, { 0x00 }), gcInstruction(0x00, { 0x05 }) })) == std::nullopt);
    // The same for arrays: type 2's i32 has a default, type 6's (ref 0) none.
    CHECK(make(joined({ { 0x41, 0x04 }, gcInstruction(0x07, { 0x02 }) })) == std::nullopt);
    CHECK(make(joined({ { 0x41, 0x04 }, gcInstruction(0x07, { 0x06 }) }))
          == ValidationErrorCode::NonDefaultableArray);
    CHECK(make(joined({ gcInstruction(0x01, { 0x00 }), { 0x41, 0x04 }, gcInstruction(0x06, { 0x06 }) }))
          == std::nullopt);
    // struct.new_default of an array type, array.new_default of a struct type.
    CHECK(make(gcInstruction(0x01, { 0x02 })) == ValidationErrorCode::NonStructType);
    CHECK(make(joined({ { 0x41, 0x04 }, gcInstruction(0x07, { 0x00 }) }))
          == ValidationErrorCode::NonArrayType);
}

TEST_CASE("Validator.arrayNewDataRefusesReferenceElements")
{
    auto const make = [](std::vector<uint8_t> const& instruction) {
        return garbageCollectionErrorOf(FuncType {},
                                        joined({ { 0x41, 0x00, 0x41, 0x04 }, instruction, { 0x1A } }));
    };
    // Bytes make numbers, packed ones included, never references: type 4 is of funcref.
    CHECK(make(gcInstruction(0x09, { 0x01, 0x00 })) == std::nullopt);
    CHECK(make(gcInstruction(0x09, { 0x02, 0x00 })) == std::nullopt);
    CHECK(make(gcInstruction(0x09, { 0x04, 0x00 })) == ValidationErrorCode::NonNumericArray);
    CHECK(make(gcInstruction(0x09, { 0x02, 0x01 })) == ValidationErrorCode::UnknownDataSegment);
    // An element segment fills an array whose elements its type matches: segment 0 is of funcref, 1 of
    // (ref null 0).
    CHECK(make(gcInstruction(0x0A, { 0x04, 0x00 })) == std::nullopt);
    CHECK(make(gcInstruction(0x0A, { 0x04, 0x01 })) == ValidationErrorCode::TypeMismatch);
    CHECK(make(gcInstruction(0x0A, { 0x02, 0x00 })) == ValidationErrorCode::TypeMismatch);
    CHECK(make(gcInstruction(0x0A, { 0x04, 0x02 })) == ValidationErrorCode::UnknownElemSegment);
    // array.init_data the same, into a mutable array.
    auto const initialize = [](uint8_t type) {
        return garbageCollectionErrorOf(
            FuncType { .params = { concrete(type, Nullable::Yes) }, .results = {} },
            joined(
                { { 0x20, 0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00 }, gcInstruction(0x12, { type, 0x00 }) }));
    };
    CHECK(initialize(1) == std::nullopt);
    CHECK(initialize(4) == ValidationErrorCode::NonNumericArray);
}

TEST_CASE("Validator.arrayCopyNeedsSubtypeElements")
{
    auto const copy = [](uint8_t destination, uint8_t source) {
        return garbageCollectionErrorOf(
            FuncType {},
            joined({ { 0xD0, destination, 0x41, 0x00, 0xD0, source, 0x41, 0x00, 0x41, 0x00 },
                     gcInstruction(0x11, { destination, source }) }));
    };
    // An immutable array may be the source, never the destination.
    CHECK(copy(2, 3) == std::nullopt);
    CHECK(copy(3, 2) == ValidationErrorCode::ImmutableArray);
    // A packed type matches only itself.
    CHECK(copy(1, 1) == std::nullopt);
    CHECK(copy(2, 1) == ValidationErrorCode::ArrayTypesDoNotMatch);
    CHECK(copy(1, 2) == ValidationErrorCode::ArrayTypesDoNotMatch);
    // Type 11's elements are (ref null 9), a subtype of type 10's (ref null 8): copied from 11 into 10 only.
    CHECK(copy(10, 11) == std::nullopt);
    CHECK(copy(11, 10) == ValidationErrorCode::ArrayTypesDoNotMatch);
    CHECK(copy(10, 0) == ValidationErrorCode::NonArrayType);
}

TEST_CASE("Validator.brOnCastTargetMustBeSubtypeOfSource")
{
    // block (result (ref null struct)) (ref.null any) br_on_cast 0 <source> <target> drop (ref.null struct)
    // end drop. Flags 3: both nullable.
    auto const branch = [](uint8_t source, uint8_t target, uint8_t sourceOnStack) {
        return garbageCollectionErrorOf(FuncType {},
                                        joined({ { 0x02, 0x63, 0x6B, 0xD0, sourceOnStack },
                                                 gcInstruction(0x18, { 0x03, 0x00, source, target }),
                                                 { 0x1A, 0xD0, 0x6B, 0x0B, 0x1A } }));
    };
    CHECK(branch(0x6E, 0x6B, 0x6E) == std::nullopt);
    CHECK(branch(0x6E, 0x08, 0x6E) == std::nullopt);                      // (ref null 8) lies below struct
    CHECK(branch(0x6B, 0x6E, 0x6B) == ValidationErrorCode::TypeMismatch); // any is no subtype of struct
    CHECK(branch(0x6E, 0x70, 0x6E) == ValidationErrorCode::TypeMismatch); // nor func of any
    CHECK(branch(0x08, 0x09, 0x08) == std::nullopt);
    CHECK(branch(0x09, 0x08, 0x09) == ValidationErrorCode::TypeMismatch);
    // The operand must match the source; the label must take the target.
    CHECK(branch(0x6B, 0x6B, 0x6E) == ValidationErrorCode::TypeMismatch);
    CHECK(branch(0x6E, 0x6C, 0x6E) == ValidationErrorCode::TypeMismatch); // (ref null i31) is no struct
    // An unknown label.
    CHECK(garbageCollectionErrorOf(
              FuncType {},
              joined({ { 0xD0, 0x6E }, gcInstruction(0x18, { 0x03, 0x01, 0x6E, 0x6B }), { 0x1A } }))
          == ValidationErrorCode::UnknownLabel);
    // Flags 2, a non-null source and a nullable target: the target must be a subtype of the source, and
    // (ref null struct) is none of (ref any).
    auto const flagged = [](uint8_t flags) {
        return garbageCollectionErrorOf(FuncType {},
                                        joined({ { 0x02, 0x63, 0x6B, 0xD0, 0x6E, 0xD4 },
                                                 gcInstruction(0x18, { flags, 0x00, 0x6E, 0x6B }),
                                                 { 0x1A, 0xD0, 0x6B, 0x0B, 0x1A } }));
    };
    CHECK(flagged(0x02) == ValidationErrorCode::TypeMismatch);
    CHECK(flagged(0x03) == std::nullopt);
    // A label of no types has none for the target to take.
    CHECK(garbageCollectionErrorOf(FuncType {},
                                   joined({ { 0x02, 0x40, 0xD0, 0x6E },
                                            gcInstruction(0x18, { 0x03, 0x00, 0x6E, 0x6B }),
                                            { 0x1A, 0x0B } }))
          == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.brOnCastFailLabelGetsDifferenceType")
{
    // block (result <label>) (ref.null any) br_on_cast_fail 0 <flags> any struct, its fallthrough stored
    // in a local of (ref null struct), then (ref.i31 (i32.const 0)) end drop. A null passes a cast to a
    // nullable target, so the failing branch never carries one: flags 3 (both nullable) give the label
    // (ref any), flags 1 (the target non-null) (ref null any).
    auto const branch = [](uint8_t flags, std::vector<uint8_t> const& label) {
        return garbageCollectionErrorOf(FuncType {},
                                        joined({ { 0x02 },
                                                 label,
                                                 { 0xD0, 0x6E },
                                                 gcInstruction(0x19, { flags, 0x00, 0x6E, 0x6B }),
                                                 { 0x21, 0x00, 0x41, 0x00 },
                                                 gcInstruction(0x1C),
                                                 { 0x0B, 0x1A } }),
                                        { abstract(AbstractHeapType::Struct, Nullable::Yes) });
    };
    CHECK(branch(0x03, { 0x64, 0x6E }) == std::nullopt);
    CHECK(branch(0x01, { 0x64, 0x6E }) == ValidationErrorCode::TypeMismatch);
    CHECK(branch(0x01, { 0x63, 0x6E }) == std::nullopt);
    // br_on_cast is the other way about: its label gets the target, its fallthrough the difference.
    auto const success = [](uint8_t flags,
                            std::vector<uint8_t> const& label,
                            std::vector<uint8_t> const& fallthrough) {
        return garbageCollectionErrorOf(
            FuncType {},
            joined({ { 0x02 },
                     label,
                     { 0xD0, 0x6E },
                     gcInstruction(0x18, { flags, 0x00, 0x6E, 0x6B }),
                     { 0x21, 0x00, 0xD0, 0x6B, 0x0B, 0x1A } }),
            { isoline::binary::ValueType { .kind = isoline::binary::ValueKind::Ref,
                                           .nullable = fallthrough[0] == 0x63 ? Nullable::Yes : Nullable::No,
                                           .heap = { .kind = AbstractHeapType::Any } } });
    };
    CHECK(success(0x03, { 0x63, 0x6B }, { 0x64 }) == std::nullopt);
    CHECK(success(0x01, { 0x63, 0x6B }, { 0x63 }) == std::nullopt);
    CHECK(success(0x01, { 0x63, 0x6B }, { 0x64 }) == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.refEqNeedsEq")
{
    auto const compare = [](isoline::binary::ValueType const& type) {
        return garbageCollectionErrorOf(FuncType { .params = { type, type }, .results = { I32 } },
                                        { 0x20, 0x00, 0x20, 0x01, 0xD3 });
    };
    CHECK(compare(abstract(AbstractHeapType::Eq, Nullable::Yes)) == std::nullopt);
    CHECK(compare(abstract(AbstractHeapType::I31, Nullable::No)) == std::nullopt);
    CHECK(compare(abstract(AbstractHeapType::None, Nullable::Yes)) == std::nullopt);
    CHECK(compare(concrete(0, Nullable::Yes)) == std::nullopt);
    CHECK(compare(abstract(AbstractHeapType::Any, Nullable::Yes)) == ValidationErrorCode::TypeMismatch);
    CHECK(compare(FuncRef) == ValidationErrorCode::TypeMismatch);
    CHECK(compare(concrete(7, Nullable::Yes)) == ValidationErrorCode::TypeMismatch);
    // Both operands are eqrefs, the lower one as much as the top one.
    auto const anyRef = abstract(AbstractHeapType::Any, Nullable::Yes);
    auto const eqRef = abstract(AbstractHeapType::Eq, Nullable::Yes);
    CHECK(garbageCollectionErrorOf(FuncType { .params = { anyRef, eqRef }, .results = { I32 } },
                                   { 0x20, 0x00, 0x20, 0x01, 0xD3 })
          == ValidationErrorCode::TypeMismatch);
    CHECK(garbageCollectionErrorOf(FuncType { .params = { eqRef, anyRef }, .results = { I32 } },
                                   { 0x20, 0x00, 0x20, 0x01, 0xD3 })
          == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.convertsKeepNullability")
{
    // any.convert_extern and extern.convert_any keep their operand's nullability, and an unknown operand's
    // (ref bot) gives a non-null result.
    auto const convert =
        [](isoline::binary::ValueType const& param, isoline::binary::ValueType const& result, uint8_t code) {
            return garbageCollectionErrorOf(FuncType { .params = { param }, .results = { result } },
                                            joined({ { 0x20, 0x00 }, gcInstruction(code) }));
        };
    using enum AbstractHeapType;
    CHECK(convert(abstract(Extern, Nullable::No), abstract(Any, Nullable::No), 0x1A) == std::nullopt);
    CHECK(convert(abstract(Extern, Nullable::Yes), abstract(Any, Nullable::Yes), 0x1A) == std::nullopt);
    CHECK(convert(abstract(Extern, Nullable::Yes), abstract(Any, Nullable::No), 0x1A)
          == ValidationErrorCode::TypeMismatch);
    CHECK(convert(abstract(Any, Nullable::No), abstract(Extern, Nullable::No), 0x1B) == std::nullopt);
    CHECK(convert(concrete(0, Nullable::No), abstract(Extern, Nullable::No), 0x1B) == std::nullopt);
    CHECK(convert(abstract(Any, Nullable::Yes), abstract(Extern, Nullable::No), 0x1B)
          == ValidationErrorCode::TypeMismatch);
    CHECK(convert(abstract(Extern, Nullable::No), abstract(Extern, Nullable::No), 0x1B)
          == ValidationErrorCode::TypeMismatch);
    CHECK(convert(FuncRef, abstract(Any, Nullable::Yes), 0x1A) == ValidationErrorCode::TypeMismatch);
    CHECK(garbageCollectionErrorOf(FuncType { .params = {}, .results = { abstract(Any, Nullable::No) } },
                                   joined({ { 0x00 }, gcInstruction(0x1A) }))
          == std::nullopt);
}

TEST_CASE("Validator.castsTakeTheirTargetsHierarchy")
{
    // ref.test and ref.cast take any reference of their target's hierarchy, admitting null, whatever the
    // target's nullability: ref.cast's result has the target's.
    auto const cast = [](isoline::binary::ValueType const& param,
                         std::vector<uint8_t> const& instruction,
                         isoline::binary::ValueType const& result) {
        return garbageCollectionErrorOf(FuncType { .params = { param }, .results = { result } },
                                        joined({ { 0x20, 0x00 }, instruction }));
    };
    auto const anyRef = abstract(AbstractHeapType::Any, Nullable::Yes);
    CHECK(cast(anyRef, gcInstruction(0x14, { 0x00 }), I32) == std::nullopt);
    CHECK(cast(anyRef, gcInstruction(0x15, { 0x6C }), I32) == std::nullopt);
    CHECK(cast(anyRef, gcInstruction(0x16, { 0x09 }), concrete(9, Nullable::No)) == std::nullopt);
    CHECK(cast(anyRef, gcInstruction(0x17, { 0x09 }), concrete(9, Nullable::No))
          == ValidationErrorCode::TypeMismatch);
    CHECK(cast(anyRef, gcInstruction(0x17, { 0x09 }), concrete(8, Nullable::Yes)) == std::nullopt);
    CHECK(cast(FuncRef, gcInstruction(0x14, { 0x00 }), I32) == ValidationErrorCode::TypeMismatch);
    CHECK(cast(FuncRef, gcInstruction(0x14, { 0x07 }), I32) == std::nullopt);
    CHECK(cast(anyRef, gcInstruction(0x14, { 0x30 }), I32) == ValidationErrorCode::UnknownType);
}

TEST_CASE("Validator.arrayNewFixedCountCostsWhatTheStackHolds")
{
    // array.new_fixed pops as many operands as it names: in unreachable code the polymorphic stack supplies
    // them, so 2^32 - 1 of them validate at once; in reachable code they must be there.
    auto const make = [](std::vector<uint8_t> const& operands, std::vector<uint8_t> const& count) {
        auto instruction = std::vector<uint8_t> { 0xFB, 0x08, 0x02 };
        instruction.insert(instruction.end(), count.begin(), count.end());
        return garbageCollectionErrorOf(FuncType {}, joined({ operands, instruction, { 0x1A } }));
    };
    auto const most = std::vector<uint8_t> { 0xFF, 0xFF, 0xFF, 0xFF, 0x0F };
    CHECK(make({ 0x00 }, most) == std::nullopt);
    CHECK(make({ 0x00, 0x41, 0x01 }, most) == std::nullopt);
    CHECK(make({ 0x00, 0x42, 0x01 }, most) == ValidationErrorCode::TypeMismatch);
    CHECK(make({ 0x41, 0x01 }, most) == ValidationErrorCode::TypeMismatch);
    CHECK(make({ 0x41, 0x01, 0x41, 0x02 }, { 0x02 }) == std::nullopt);
    CHECK(make({ 0x41, 0x01, 0x41, 0x02 }, { 0x03 }) == ValidationErrorCode::TypeMismatch);
    CHECK(make({}, { 0x00 }) == std::nullopt);
    // An operand of the enclosing block is none of a block's: below its floor nothing is popped.
    CHECK(garbageCollectionErrorOf(FuncType {},
                                   { 0x41, 0x01, 0x02, 0x40, 0xFB, 0x08, 0x02, 0x01, 0x00, 0x0B, 0x1A })
          == ValidationErrorCode::TypeMismatch);
    // An unknown operand, as select pushes at an unreachable frame's floor, is of any element type.
    CHECK(make({ 0x00, 0x1B }, { 0x01 }) == std::nullopt);
}

TEST_CASE("Validator.constantStructNew")
{
    // GC's constant instructions build objects in a global's initializer: struct.new, struct.new_default,
    // array.new, array.new_default, array.new_fixed, ref.i31 and the conversions.
    auto const global = [](isoline::binary::ValueType const& type, std::vector<uint8_t> init) {
        auto builder = garbageCollectionModule(FuncType {}, {});
        builder.global(GlobalType { .type = type, .mutability = Mutability::Const }, std::move(init));
        return errorOf(builder, FeatureSet::wasm3());
    };
    CHECK(global(concrete(0, Nullable::No),
                 joined({ { 0x41, 0x01, 0x41, 0x02, 0x42, 0x03 }, gcInstruction(0x00, { 0x00 }) }))
          == std::nullopt);
    CHECK(global(concrete(5, Nullable::No),
                 joined({ gcInstruction(0x01, { 0x00 }), gcInstruction(0x00, { 0x05 }) }))
          == std::nullopt);
    CHECK(global(concrete(2, Nullable::No),
                 joined({ { 0x41, 0x01, 0x41, 0x02 }, gcInstruction(0x08, { 0x02, 0x02 }) }))
          == std::nullopt);
    CHECK(global(concrete(2, Nullable::No),
                 joined({ { 0x41, 0x07, 0x41, 0x02 }, gcInstruction(0x06, { 0x02 }) }))
          == std::nullopt);
    CHECK(global(concrete(2, Nullable::No), joined({ { 0x41, 0x02 }, gcInstruction(0x07, { 0x02 }) }))
          == std::nullopt);
    CHECK(
        global(abstract(AbstractHeapType::I31, Nullable::No), joined({ { 0x41, 0x02 }, gcInstruction(0x1C) }))
        == std::nullopt);
    // Typed: a struct.new of the wrong fields, and of another type than the global's.
    CHECK(global(concrete(0, Nullable::No),
                 joined({ { 0x41, 0x01, 0x41, 0x02 }, gcInstruction(0x00, { 0x00 }) }))
          == ValidationErrorCode::TypeMismatch);
    CHECK(global(concrete(5, Nullable::No), gcInstruction(0x01, { 0x00 }))
          == ValidationErrorCode::TypeMismatch);
    // Instructions that read or write an object are no constant ones.
    CHECK(global(I32, joined({ { 0xD0, 0x00 }, gcInstruction(0x02, { 0x00, 0x01 }) }))
          == ValidationErrorCode::ConstantExpressionRequired);
    CHECK(global(I32, joined({ { 0xD0, 0x02 }, gcInstruction(0x0F) }))
          == ValidationErrorCode::ConstantExpressionRequired);
}

TEST_CASE("Validator.constantGlobalGetSeesEarlierGlobals")
{
    // With GC, a global's initializer may read an immutable global defined before it, and a segment's
    // constant expressions any global; a table's initializer, checked before the globals, the imported
    // ones only. Without GC every constant expression sees the imported globals only, and reading a
    // defined one names GC as what would admit it.
    auto const constant = [](isoline::binary::ValueType const& type,
                             Mutability mutability = Mutability::Const) {
        return GlobalType { .type = type, .mutability = mutability };
    };
    auto const globals =
        [&](std::vector<uint8_t> secondInit, Mutability firstMutability, FeatureSet features) {
            auto builder = ModuleBuilder {};
            builder.global(constant(I32, firstMutability), { 0x41, 0x05 })
                .global(constant(I32), std::move(secondInit));
            return validated(builder, features);
        };
    CHECK(globals({ 0x23, 0x00 }, Mutability::Const, FeatureSet::wasm3()).has_value());
    CHECK(globals({ 0x23, 0x00, 0x41, 0x01, 0x6A }, Mutability::Const, FeatureSet::wasm3()).has_value());
    auto const mutableFirst = globals({ 0x23, 0x00 }, Mutability::Var, FeatureSet::wasm3());
    REQUIRE_FALSE(mutableFirst.has_value());
    CHECK(mutableFirst.error().code == ValidationErrorCode::ConstantExpressionRequired);
    auto const itself = globals({ 0x23, 0x01 }, Mutability::Const, FeatureSet::wasm3());
    REQUIRE_FALSE(itself.has_value());
    CHECK(itself.error()
          == ValidationError { ValidationErrorCode::UnknownGlobal, NoFunction, NoInstruction, 1 });
    auto const withoutGarbageCollection =
        globals({ 0x23, 0x00 }, Mutability::Const, FeatureSet::wasm3().without(Feature::GarbageCollection));
    REQUIRE_FALSE(withoutGarbageCollection.has_value());
    CHECK(withoutGarbageCollection.error()
          == ValidationError { ValidationErrorCode::UnknownGlobal,
                               NoFunction,
                               NoInstruction,
                               0,
                               std::nullopt,
                               Feature::GarbageCollection });
    // A mutable one GC would refuse as well, so GC is not named.
    auto const mutableWithoutGarbageCollection =
        globals({ 0x23, 0x00 }, Mutability::Var, FeatureSet::wasm3().without(Feature::GarbageCollection));
    REQUIRE_FALSE(mutableWithoutGarbageCollection.has_value());
    CHECK(mutableWithoutGarbageCollection.error()
          == ValidationError { ValidationErrorCode::UnknownGlobal, NoFunction, NoInstruction, 0 });

    // A data segment's offset reads a defined global with GC only.
    auto data = ModuleBuilder {};
    data.memory(atLeast(1)).global(constant(I32), { 0x41, 0x00 }).data({ 0x00, 0x23, 0x00, 0x0B, 0x00 });
    CHECK(errorOf(data, FeatureSet::wasm3()) == std::nullopt);
    CHECK(errorOf(data, FeatureSet::wasm3().without(Feature::GarbageCollection))
          == ValidationErrorCode::UnknownGlobal);
    // A table's initializer reads the imported globals only, with GC too.
    auto const table = [&](bool imported) {
        auto builder = ModuleBuilder {};
        if (imported)
            builder.importGlobal("host", "g", constant(FuncRef));
        else
            builder.global(constant(FuncRef), { 0xD0, 0x70 });
        builder.table(TableType { .element = FuncRef, .limits = atLeast(1) }, { 0x23, 0x00 });
        return validated(builder, FeatureSet::wasm3());
    };
    CHECK(table(true).has_value());
    auto const definedForTable = table(false);
    REQUIRE_FALSE(definedForTable.has_value());
    CHECK(definedForTable.error()
          == ValidationError { ValidationErrorCode::UnknownGlobal, NoFunction, NoInstruction, 0 });
}

TEST_CASE("Validator.importMatchesBySubtype")
{
    // An imported global of a subtype stands where its supertype is required, in a constant expression and
    // in a body, never the other way about: type 9 is declared below type 8. (Linking an export to an import
    // by subtype is Instantiate.importsMatchDeclaredSubtypes'.)
    auto const module = [](uint8_t imported, uint8_t required) {
        auto builder = garbageCollectionModule(
            FuncType { .params = {}, .results = { concrete(required, Nullable::Yes) } }, { 0x23, 0x00 });
        builder
            .importGlobal(
                "host",
                "g",
                GlobalType { .type = concrete(imported, Nullable::Yes), .mutability = Mutability::Const })
            .global(GlobalType { .type = concrete(required, Nullable::Yes), .mutability = Mutability::Const },
                    { 0x23, 0x00 });
        return errorOf(builder, FeatureSet::wasm3());
    };
    CHECK(module(9, 8) == std::nullopt);
    CHECK(module(8, 8) == std::nullopt);
    CHECK(module(8, 9) == ValidationErrorCode::TypeMismatch);
    CHECK(module(0, 8) == ValidationErrorCode::TypeMismatch);
    // An imported function of the subtype is called through its own type, its result a subtype.
    auto calling = ModuleBuilder {};
    calling.typeEntry({ 0x50, 0x00, 0x5F, 0x00 })
        .typeEntry({ 0x50, 0x01, 0x00, 0x5F, 0x00 })
        .type(FuncType { .params = {}, .results = { concrete(1, Nullable::Yes) } })
        .type(FuncType { .params = {}, .results = { concrete(0, Nullable::Yes) } })
        .importFunction("host", "f", 2)
        .function(3, {}, { 0x10, 0x00 });
    CHECK(errorOf(calling, FeatureSet::wasm3()) == std::nullopt);
}

TEST_CASE("Validator.everyGcOpcodeRowHasARule")
{
    // Every GC row of OpcodeTable has its typing rule: one valid body per row, each leaving nothing behind,
    // in a function taking a (ref null 0), a (ref null 2) and an i32.
    using isoline::binary::Opcode;
    auto const struct0 = std::vector<uint8_t> { 0x20, 0x00 };
    auto const array2 = std::vector<uint8_t> { 0x20, 0x01 };
    auto const i32 = std::vector<uint8_t> { 0x20, 0x02 };
    auto const bodies = std::to_array<std::pair<Opcode, std::vector<uint8_t>>>({
        { Opcode::RefEq, joined({ struct0, struct0, { 0xD3, 0x1A } }) },
        { Opcode::StructNew, joined({ i32, i32, { 0x42, 0x00 }, gcInstruction(0x00, { 0x00 }), { 0x1A } }) },
        { Opcode::StructNewDefault, joined({ gcInstruction(0x01, { 0x00 }), { 0x1A } }) },
        { Opcode::StructGet, joined({ struct0, gcInstruction(0x02, { 0x00, 0x01 }), { 0x1A } }) },
        { Opcode::StructGetS, joined({ struct0, gcInstruction(0x03, { 0x00, 0x00 }), { 0x1A } }) },
        { Opcode::StructGetU, joined({ struct0, gcInstruction(0x04, { 0x00, 0x00 }), { 0x1A } }) },
        { Opcode::StructSet, joined({ struct0, i32, gcInstruction(0x05, { 0x00, 0x00 }) }) },
        { Opcode::ArrayNew, joined({ i32, i32, gcInstruction(0x06, { 0x02 }), { 0x1A } }) },
        { Opcode::ArrayNewDefault, joined({ i32, gcInstruction(0x07, { 0x02 }), { 0x1A } }) },
        { Opcode::ArrayNewFixed, joined({ i32, i32, gcInstruction(0x08, { 0x02, 0x02 }), { 0x1A } }) },
        { Opcode::ArrayNewData, joined({ i32, i32, gcInstruction(0x09, { 0x02, 0x00 }), { 0x1A } }) },
        { Opcode::ArrayNewElem, joined({ i32, i32, gcInstruction(0x0A, { 0x04, 0x00 }), { 0x1A } }) },
        { Opcode::ArrayGet, joined({ array2, i32, gcInstruction(0x0B, { 0x02 }), { 0x1A } }) },
        { Opcode::ArrayGetS, joined({ { 0xD0, 0x01 }, i32, gcInstruction(0x0C, { 0x01 }), { 0x1A } }) },
        { Opcode::ArrayGetU, joined({ { 0xD0, 0x01 }, i32, gcInstruction(0x0D, { 0x01 }), { 0x1A } }) },
        { Opcode::ArraySet, joined({ array2, i32, i32, gcInstruction(0x0E, { 0x02 }) }) },
        { Opcode::ArrayLen, joined({ array2, gcInstruction(0x0F), { 0x1A } }) },
        { Opcode::ArrayFill, joined({ array2, i32, i32, i32, gcInstruction(0x10, { 0x02 }) }) },
        { Opcode::ArrayCopy,
          joined({ array2, i32, { 0xD0, 0x03 }, i32, i32, gcInstruction(0x11, { 0x02, 0x03 }) }) },
        { Opcode::ArrayInitData, joined({ array2, i32, i32, i32, gcInstruction(0x12, { 0x02, 0x00 }) }) },
        { Opcode::ArrayInitElem,
          joined({ { 0xD0, 0x04 }, i32, i32, i32, gcInstruction(0x13, { 0x04, 0x00 }) }) },
        { Opcode::RefTest, joined({ struct0, gcInstruction(0x14, { 0x6B }), { 0x1A } }) },
        { Opcode::RefTestNull, joined({ struct0, gcInstruction(0x15, { 0x6D }), { 0x1A } }) },
        { Opcode::RefCast, joined({ struct0, gcInstruction(0x16, { 0x00 }), { 0x1A } }) },
        { Opcode::RefCastNull, joined({ struct0, gcInstruction(0x17, { 0x6E }), { 0x1A } }) },
        { Opcode::BrOnCast,
          joined({ { 0x02, 0x63, 0x00 },
                   struct0,
                   gcInstruction(0x18, { 0x03, 0x00, 0x6B, 0x00 }),
                   { 0x1A, 0xD0, 0x00, 0x0B, 0x1A } }) },
        { Opcode::BrOnCastFail,
          joined({ { 0x02, 0x63, 0x6B },
                   struct0,
                   gcInstruction(0x19, { 0x01, 0x00, 0x6B, 0x00 }),
                   { 0x0B, 0x1A } }) },
        { Opcode::AnyConvertExtern, joined({ { 0xD0, 0x6F }, gcInstruction(0x1A), { 0x1A } }) },
        { Opcode::ExternConvertAny, joined({ struct0, gcInstruction(0x1B), { 0x1A } }) },
        { Opcode::RefI31, joined({ i32, gcInstruction(0x1C), { 0x1A } }) },
        { Opcode::I31GetS, joined({ i32, gcInstruction(0x1C), gcInstruction(0x1D), { 0x1A } }) },
        { Opcode::I31GetU, joined({ i32, gcInstruction(0x1C), gcInstruction(0x1E), { 0x1A } }) },
    });
    auto const type =
        FuncType { .params = { concrete(0, Nullable::Yes), concrete(2, Nullable::Yes), I32 }, .results = {} };
    auto rows = 0;
    for (auto const& row: isoline::binary::OpcodeTable)
    {
        if (row.proposal != Feature::GarbageCollection)
            continue;
        INFO(row.text);
        ++rows;
        auto const body =
            std::ranges::find(bodies, row.opcode, [](auto const& entry) { return entry.first; });
        REQUIRE(body != bodies.end());
        CHECK(garbageCollectionErrorOf(type, body->second) == std::nullopt);
    }
    CHECK(rows == 32);
    CHECK(bodies.size() == 32);
}

TEST_CASE("Validator.valueTypesNamingStructTypesFollowTheirHierarchy")
{
    // A struct type lies under struct, eq and any, never under func: every value type outside the type
    // section may name one, and is checked by that hierarchy. Type 0 is (struct), type 1 (func), type 2
    // (func (result funcref)).
    auto const features = FeatureSet::wasm3();
    auto const structRef = refNullTo(0);
    auto const withTypes = [] {
        auto builder = ModuleBuilder {};
        builder.typeEntry({ 0x5F, 0x00 })
            .type(FuncType {})
            .type(FuncType { .params = {}, .results = { FuncRef } });
        return builder;
    };
    auto const mismatched = [&](ModuleBuilder const& builder) {
        CHECK(errorOf(builder, features) == ValidationErrorCode::TypeMismatch);
    };
    auto const valid = [&](ModuleBuilder const& builder) {
        CHECK(errorOf(builder, features) == std::nullopt);
    };

    SECTION("a (ref null $s) local returned as funcref")
    {
        auto builder = withTypes();
        builder.function(2, { structRef }, { 0x20, 0x00 });
        mismatched(builder);
    }
    SECTION("ref.null nofunc where (ref null $s) is expected, and ref.null none")
    {
        auto global = withTypes();
        global.global(GlobalType { .type = structRef, .mutability = Mutability::Const }, { 0xD0, 0x73 });
        mismatched(global);
        auto local = withTypes();
        local.function(1, { structRef }, { 0xD0, 0x73, 0x21, 0x00 });
        mismatched(local);
        auto none = withTypes();
        none.global(GlobalType { .type = structRef, .mutability = Mutability::Const }, { 0xD0, 0x71 })
            .function(1, { structRef }, { 0xD0, 0x71, 0x21, 0x00 });
        valid(none);
    }
    SECTION("a (ref null $s) table used by call_indirect")
    {
        auto builder = withTypes();
        builder.table(TableType { .element = structRef, .limits = atLeast(1) })
            .function(1, {}, { 0x41, 0x00, 0x11, 0x01, 0x00 });
        mismatched(builder);
    }
    SECTION("imports")
    {
        auto global = withTypes();
        global.importGlobal("m", "g", GlobalType { .type = structRef, .mutability = Mutability::Const });
        valid(global);
        auto table = withTypes();
        table.importTable("m", "t", TableType { .element = structRef, .limits = atLeast(1) });
        valid(table);
    }
    SECTION("an element segment")
    {
        // A passive segment of type (ref null 0) and no items.
        auto builder = withTypes();
        builder.element({ 0x05, 0x63, 0x00, 0x00 });
        valid(builder);
    }
    SECTION("instructions")
    {
        // block (result (ref null 0)) ref.null none end drop; ref.null 0 drop; ref.null 0 ref.null none
        // i32.const 0 select (result (ref null 0)) drop.
        for (auto const& body: std::to_array<std::vector<uint8_t>>({
                 { 0x02, 0x63, 0x00, 0xD0, 0x71, 0x0B, 0x1A },
                 { 0xD0, 0x00, 0x1A },
                 { 0xD0, 0x00, 0xD0, 0x71, 0x41, 0x00, 0x1C, 0x01, 0x63, 0x00, 0x1A },
             }))
        {
            CAPTURE(body);
            auto builder = withTypes();
            builder.function(1, {}, body);
            valid(builder);
        }
    }
    SECTION("the same places naming a function type stay valid")
    {
        auto const functionRef = refNullTo(1);
        auto builder = withTypes();
        builder.importGlobal("m", "g", GlobalType { .type = functionRef, .mutability = Mutability::Const })
            .table(TableType { .element = functionRef, .limits = atLeast(1) })
            .global(GlobalType { .type = functionRef, .mutability = Mutability::Const }, { 0xD0, 0x73 })
            .element({ 0x05, 0x63, 0x01, 0x00 })
            .function(2, { functionRef }, { 0x20, 0x00 })
            .function(1, {}, { 0x41, 0x00, 0x11, 0x01, 0x00, 0xD0, 0x01, 0x1A });
        CHECK(errorOf(builder, features) == std::nullopt);
    }
}

TEST_CASE("Validator.garbageCollectionConstantsAreTyped")
{
    // GC's constant instructions are constant, and a constant expression holding one is typed as a body is.
    // Type 0 is (struct), type 1 (array (mut i32)).
    auto const features = FeatureSet::wasm3();
    auto const anyRef = isoline::binary::ValueType {
        .kind = isoline::binary::ValueKind::Ref,
        .nullable = isoline::binary::Nullable::Yes,
        .heap = { .kind = isoline::binary::AbstractHeapType::Any },
    };
    auto const errorOfGlobal = [&](std::vector<uint8_t> init) {
        auto builder = ModuleBuilder {};
        builder.typeEntry({ 0x5F, 0x00 })
            .typeEntry({ 0x5E, 0x7F, 0x01 })
            .global(GlobalType { .type = anyRef, .mutability = Mutability::Const }, std::move(init));
        return errorOf(builder, features);
    };
    // struct.new 0, struct.new_default 0, array.new 1, array.new_default 1, array.new_fixed 1 0, ref.i31 and
    // any.convert_extern make an anyref; extern.convert_any an externref, which is no anyref.
    for (auto const& init: std::to_array<std::vector<uint8_t>>({
             { 0xFB, 0x00, 0x00 },
             { 0xFB, 0x01, 0x00 },
             { 0x41, 0x00, 0x41, 0x00, 0xFB, 0x06, 0x01 },
             { 0x41, 0x00, 0xFB, 0x07, 0x01 },
             { 0xFB, 0x08, 0x01, 0x00 },
             { 0x41, 0x00, 0xFB, 0x1C },
             { 0xD0, 0x6F, 0xFB, 0x1A },
         }))
    {
        CAPTURE(init);
        CHECK(errorOfGlobal(init) == std::nullopt);
    }
    CHECK(errorOfGlobal({ 0xD0, 0x6E, 0xFB, 0x1B }) == ValidationErrorCode::TypeMismatch);
    // A GC instruction that is not constant stays refused as one: ref.null 0, struct.get 0 0.
    CHECK(errorOfGlobal({ 0xD0, 0x00, 0xFB, 0x02, 0x00, 0x00 })
          == ValidationErrorCode::ConstantExpressionRequired);
}

TEST_CASE("Validator.threadsInstructionsAreUnsupported")
{
    // Every threads instruction decodes under all(), and validation refuses it once the module is typed,
    // the fence included, as an error naming the proposal: no engine runs them yet, so none may reach one
    // and end the process.
    using isoline::binary::OpcodeTable;
    using isoline::binary::testing::fixtureOf;
    using isoline::binary::testing::isThreadsRow;
    using isoline::binary::testing::moduleOf;
    auto refused = std::size_t { 0 };
    for (auto const& row: OpcodeTable)
    {
        if (!isThreadsRow(row.opcode))
            continue;
        INFO(row.text);
        auto const bytes = moduleOf(fixtureOf(row)).build();
        auto const module = decodeModule(bytes, FeatureSet::all());
        REQUIRE(module.has_value());
        auto const result = validateModule(*module, FeatureSet::all());
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == ValidationErrorCode::UnsupportedProposal);
        CHECK(result.error().subject == static_cast<uint32_t>(Feature::Threads));
        CHECK(specMessage(result.error()) == "unsupported proposal threads");
        // Typed in full first, the error names the instruction: function 1's, after its operands.
        CHECK(result.error().function == 1U);
        auto const& body = module->code.at(1).body;
        auto const position = std::ranges::find(body, row.opcode, &isoline::binary::Instruction::opcode);
        REQUIRE(position != body.end());
        auto const expected = static_cast<uint32_t>(std::ranges::distance(body.begin(), position));
        CHECK(result.error().instruction == expected);
        ++refused;
    }
    CHECK(refused == 67);
    CHECK(isoline::validate::UnrunnableProposals
          == FeatureSet::none().with(Feature::Threads).with(Feature::GarbageCollection));
}

TEST_CASE("Validator.otherProposalsStayRunnable")
{
    // Only an unrunnable proposal's instructions are refused: under every feature, with threads unrunnable,
    // an instruction of another proposal (sign extension's i32.extend8_s) validates.
    CHECK(validated(i32FunctionOf({ 0x41, 0x01, 0xC0 }), FeatureSet::all()).has_value());
}

TEST_CASE("Validator.unsupportedInstructionNamesItsFunctionAfterImports")
{
    // The refusal names the function in the function index space, imports first: two imported functions,
    // then a defined function without atomics, then the one with an atomic store, function 3.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = { I32 }, .results = {} })
        .importFunction("m", "a", 0)
        .importFunction("m", "b", 0)
        .function(0, {}, { 0x01 })
        .function(1, {}, { 0x20, 0x00, 0x20, 0x00, 0xFE, 0x17, 0x02, 0x00 })
        .memory(MemoryType { .limits = { .min = 1, .max = 1 } });
    auto const bytes = builder.build();
    auto const module = decodeModule(bytes, FeatureSet::all());
    REQUIRE(module.has_value());
    auto const result = validateModule(*module, FeatureSet::all());
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code == ValidationErrorCode::UnsupportedProposal);
    CHECK(result.error().function == 3U);
    // After its two operands: local.get 0, local.get 0, i32.atomic.store.
    CHECK(result.error().instruction == 2U);
    CHECK(module->code.at(1).body.at(2).opcode == isoline::binary::Opcode::I32AtomicStore);
}

TEST_CASE("Validator.sharedMemoryNeedsMaximum")
{
    // valid.ml: a shared memory must declare a maximum, checked after its limits; an invalid module,
    // whether or not an engine could run it, so the error is the spec's, not Isoline's refusal.
    auto const threads = FeatureSet::all();
    auto const sharedOf = [](Limits limits) {
        return MemoryType { .limits = limits, .sharing = isoline::binary::Sharing::Shared };
    };
    auto defined = ModuleBuilder {};
    defined.memory(sharedOf(atLeast(1)));
    auto const result = validated(defined, threads);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code == ValidationErrorCode::SharedMemoryMustHaveMaximum);
    CHECK(result.error().function == NoFunction);
    CHECK(specMessage(result.error()) == "shared memory must have maximum");
    CHECK_FALSE(isoline::validate::isUnsupported(result.error().code));
    auto imported = ModuleBuilder {};
    imported.importMemory("m", "mem", sharedOf(atLeast(1)));
    CHECK(errorOf(imported, threads) == ValidationErrorCode::SharedMemoryMustHaveMaximum);
    // The limits come first: a minimum past the bound is that error, not this one.
    auto tooLarge = ModuleBuilder {};
    tooLarge.memory(sharedOf(atLeast(70000)));
    CHECK(errorOf(tooLarge, threads) == ValidationErrorCode::MemorySizeMustBeAtMost);
    auto inverted = ModuleBuilder {};
    inverted.memory(sharedOf(between(2, 1)));
    CHECK(errorOf(inverted, threads) == ValidationErrorCode::SizeMinimumMustNotBeGreaterThanMaximum);
}

TEST_CASE("Validator.sharedMemoryIsUnsupported")
{
    // A valid shared memory, defined or imported, of every address type and page size, is refused with an
    // error naming threads until a store can hold one (UnrunnableProposals), so that guest input never
    // reaches runtime::Store::addMemory's precondition.
    auto const threads = FeatureSet::all();
    for (auto const addressType: { isoline::binary::AddressType::I32, isoline::binary::AddressType::I64 })
        for (auto const pageSizeLog2: { isoline::binary::DefaultPageSizeLog2, uint8_t { 0 } })
        {
            auto const type = MemoryType { .limits = { .min = 1, .max = 2, .addressType = addressType },
                                           .pageSizeLog2 = pageSizeLog2,
                                           .sharing = isoline::binary::Sharing::Shared };
            auto defined = ModuleBuilder {};
            defined.memory(type);
            auto const result = validated(defined, threads);
            REQUIRE_FALSE(result.has_value());
            CHECK(result.error().code == ValidationErrorCode::UnsupportedProposal);
            CHECK(result.error().subject == static_cast<uint32_t>(Feature::Threads));
            CHECK(result.error().function == NoFunction);
            CHECK(specMessage(result.error()) == "unsupported proposal threads");
            CHECK(isoline::validate::isUnsupported(result.error().code));
            auto imported = ModuleBuilder {};
            imported.importMemory("m", "mem", type);
            CHECK(errorOf(imported, threads) == ValidationErrorCode::UnsupportedProposal);
        }
    // The same memory unshared is valid.
    auto unshared = ModuleBuilder {};
    unshared.memory(between(1, 2));
    CHECK_FALSE(errorOf(unshared, threads).has_value());
}

namespace
{
/// The validation of a module that is valid but uses threads, which no engine runs yet: the refusal that
/// comes only once the module has been typed in full.
constexpr auto ValidButUnsupported = std::optional { ValidationErrorCode::UnsupportedProposal };

/// The bytes of a memory argument: alignment exponent @p alignment, of memory @p memory (named, with
/// multi-memory's bit 6, only when not 0), at @p offset.
std::vector<uint8_t> memArgOf(uint32_t alignment, uint32_t memory = 0, uint64_t offset = 0)
{
    constexpr auto MemoryIndexFollows = uint32_t { 0x40 };
    auto bytes = encodeU32(memory == 0 ? alignment : alignment | MemoryIndexFollows);
    if (memory != 0)
        std::ranges::copy(encodeU32(memory), std::back_inserter(bytes));
    std::ranges::copy(isoline::binary::testing::encodeU64(offset), std::back_inserter(bytes));
    return bytes;
}

/// A module of @p memories and one function of @p params to @p results: local.get of each parameter in
/// turn, then @p opcode with the memory argument @p memArg.
ModuleBuilder atomicModuleOf(std::vector<MemoryType> const& memories,
                             isoline::binary::Opcode opcode,
                             std::vector<isoline::binary::ValueType> params,
                             std::vector<isoline::binary::ValueType> results,
                             std::vector<uint8_t> const& memArg)
{
    auto body = std::vector<uint8_t> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, params.size()))
        body.insert(body.end(), { 0x20, static_cast<uint8_t>(index) });
    std::ranges::copy(isoline::binary::testing::opcodeBytes(isoline::binary::opcodeInfo(opcode)),
                      std::back_inserter(body));
    body.insert(body.end(), memArg.begin(), memArg.end());
    auto builder =
        functionOf(FuncType { .params = std::move(params), .results = std::move(results) }, std::move(body));
    for (auto const& memory: memories)
        builder.memory(memory);
    return builder;
}

/// A shared memory of 1 to 2 pages of @p addressType addresses.
MemoryType sharedMemoryOf(isoline::binary::AddressType addressType = isoline::binary::AddressType::I32)
{
    return MemoryType { .limits = { .min = 1, .max = 2, .addressType = addressType },
                        .sharing = isoline::binary::Sharing::Shared };
}

/// An unshared memory of 1 to 2 pages of @p addressType addresses.
MemoryType unsharedMemoryOf(isoline::binary::AddressType addressType = isoline::binary::AddressType::I32)
{
    return MemoryType { .limits = { .min = 1, .max = 2, .addressType = addressType } };
}

/// The value types of @p kinds.
std::vector<isoline::binary::ValueType> typesOf(std::span<isoline::binary::ValueKind const> kinds)
{
    auto types = std::vector<isoline::binary::ValueType> {};
    for (auto const kind: kinds)
        types.push_back(isoline::binary::ValueType { .kind = kind });
    return types;
}

/// The module of atomic @p row's instruction on @p memory at alignment @p alignment: an address of the
/// memory's type and the operands the row pops, then the instruction, whose result the function returns.
ModuleBuilder atomicRowModuleOf(isoline::binary::OpcodeInfo const& row,
                                isoline::binary::AtomicMemoryOperands const& operands,
                                MemoryType const& memory,
                                uint32_t alignment)
{
    auto params = typesOf(std::span { operands.operands }.first(operands.operandCount));
    params.insert(params.begin(), isoline::binary::addressValueType(memory.limits.addressType));
    auto results = std::vector<isoline::binary::ValueType> {};
    if (operands.result)
        results.push_back(isoline::binary::ValueType { .kind = *operands.result });
    return atomicModuleOf({ memory }, row.opcode, std::move(params), std::move(results), memArgOf(alignment));
}
} // namespace

TEST_CASE("Validator.atomicAlignmentMustBeNatural")
{
    // valid.ml's check_memop in Atomic mode: an atomic access, wait or notify declares exactly its natural
    // alignment. One less and one more are both refused, unlike a plain access, which may declare less.
    auto rows = 0U;
    for (auto const& row: isoline::binary::OpcodeTable)
    {
        auto const operands = isoline::binary::atomicMemoryOperandsOf(row.opcode);
        if (!operands)
            continue;
        ++rows;
        INFO(row.text);
        auto const natural = static_cast<uint32_t>(std::countr_zero(operands->widthBytes));
        for (auto const& memory: { sharedMemoryOf(), unsharedMemoryOf() })
        {
            CHECK(errorOf(atomicRowModuleOf(row, *operands, memory, natural), FeatureSet::all())
                  == ValidButUnsupported);
            auto const larger =
                validated(atomicRowModuleOf(row, *operands, memory, natural + 1), FeatureSet::all());
            REQUIRE_FALSE(larger.has_value());
            CHECK(larger.error().code == ValidationErrorCode::AtomicAlignmentMustBeNatural);
            CHECK(specMessage(larger.error()) == "atomic alignment must be natural");
            if (natural > 0)
                CHECK(errorOf(atomicRowModuleOf(row, *operands, memory, natural - 1), FeatureSet::all())
                      == ValidationErrorCode::AtomicAlignmentMustBeNatural);
        }
    }
    CHECK(rows == 66U); // every threads instruction but the fence
    // A plain load may declare less than its natural alignment.
    CHECK_FALSE(
        errorOf(atomicModuleOf(
                    { unsharedMemoryOf() }, isoline::binary::Opcode::I32Load, { I32 }, { I32 }, memArgOf(0)),
                FeatureSet::all())
            .has_value());
}

TEST_CASE("Validator.waitTypes")
{
    // wait32: [address i32 i64] -> [i32]; wait64: [address i64 i64] -> [i32]; notify: [address i32] ->
    // [i32]. The expected value is the wait's width, the timeout always an i64, the result an i32.
    using isoline::binary::Opcode;
    auto const all = FeatureSet::all();
    auto const waitOf = [](Opcode opcode,
                           std::vector<isoline::binary::ValueType> params,
                           std::vector<isoline::binary::ValueType> results,
                           uint32_t alignment) {
        return atomicModuleOf(
            { sharedMemoryOf() }, opcode, std::move(params), std::move(results), memArgOf(alignment));
    };
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicWait32, { I32, I32, I64 }, { I32 }, 2), all)
          == ValidButUnsupported);
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicWait32, { I32, I64, I64 }, { I32 }, 2), all)
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicWait32, { I32, I32, I32 }, { I32 }, 2), all)
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicWait32, { I32, I32, I64 }, { I64 }, 2), all)
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicWait64, { I32, I64, I64 }, { I32 }, 3), all)
          == ValidButUnsupported);
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicWait64, { I32, I32, I64 }, { I32 }, 3), all)
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicWait64, { I32, I64, I64 }, { I64 }, 3), all)
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicNotify, { I32, I32 }, { I32 }, 2), all) == ValidButUnsupported);
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicNotify, { I32, I64 }, { I32 }, 2), all)
          == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicNotify, { I64, I32 }, { I32 }, 2), all)
          == ValidationErrorCode::TypeMismatch);
    // Too few operands: the timeout missing.
    CHECK(errorOf(waitOf(Opcode::MemoryAtomicWait32, { I32, I32 }, { I32 }, 2), all)
          == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Validator.atomicsOnMemory64TakeI64Addresses")
{
    // On a memory of i64 addresses every atomic takes an i64 address, and its offset is a u64; on one of
    // i32 addresses an offset of 2^32 or more is out of range.
    using isoline::binary::AddressType;
    using isoline::binary::Opcode;
    auto const all = FeatureSet::all();
    for (auto const& memory: { sharedMemoryOf(AddressType::I64), unsharedMemoryOf(AddressType::I64) })
    {
        CHECK(errorOf(atomicModuleOf({ memory }, Opcode::I32AtomicLoad, { I64 }, { I32 }, memArgOf(2)), all)
              == ValidButUnsupported);
        CHECK(errorOf(atomicModuleOf({ memory }, Opcode::I32AtomicLoad, { I32 }, { I32 }, memArgOf(2)), all)
              == ValidationErrorCode::TypeMismatch);
        CHECK(errorOf(atomicModuleOf({ memory },
                                     Opcode::I64AtomicReadModifyWriteCompareExchange,
                                     { I64, I64, I64 },
                                     { I64 },
                                     memArgOf(3)),
                      all)
              == ValidButUnsupported);
        CHECK(errorOf(atomicModuleOf(
                          { memory }, Opcode::MemoryAtomicWait64, { I64, I64, I64 }, { I32 }, memArgOf(3)),
                      all)
              == ValidButUnsupported);
        CHECK(errorOf(
                  atomicModuleOf({ memory }, Opcode::MemoryAtomicNotify, { I32, I32 }, { I32 }, memArgOf(2)),
                  all)
              == ValidationErrorCode::TypeMismatch);
        for (auto const offset: { uint64_t { 1 } << 32U, uint64_t { 1 } << 63U })
            CHECK(errorOf(atomicModuleOf(
                              { memory }, Opcode::I32AtomicStore, { I64, I32 }, {}, memArgOf(2, 0, offset)),
                          all)
                  == ValidButUnsupported);
    }
    auto const narrow = sharedMemoryOf();
    CHECK(errorOf(atomicModuleOf(
                      { narrow }, Opcode::I32AtomicStore, { I32, I32 }, {}, memArgOf(2, 0, 0xFFFF'FFFF)),
                  all)
          == ValidButUnsupported);
    CHECK(
        errorOf(
            atomicModuleOf(
                { narrow }, Opcode::I32AtomicStore, { I32, I32 }, {}, memArgOf(2, 0, uint64_t { 1 } << 32U)),
            all)
        == ValidationErrorCode::OffsetOutOfRange);
}

TEST_CASE("Validator.atomicsAllowedOnUnsharedMemory")
{
    // An atomic access on an unshared memory is valid (it lowers as a plain one, D3), so it is typed in
    // full and refused only as unsupported, at the instruction; the module has no shared memory to name.
    using isoline::binary::Opcode;
    for (auto const opcode: { Opcode::I32AtomicLoad,
                              Opcode::I64AtomicStore,
                              Opcode::I32AtomicReadModifyWrite8AddU,
                              Opcode::I64AtomicReadModifyWrite32CompareExchangeU,
                              Opcode::MemoryAtomicNotify,
                              Opcode::MemoryAtomicWait32 })
    {
        auto const& row = isoline::binary::opcodeInfo(opcode);
        INFO(row.text);
        auto const operands = isoline::binary::atomicMemoryOperandsOf(opcode);
        REQUIRE(operands.has_value());
        auto const natural = static_cast<uint32_t>(std::countr_zero(operands->widthBytes));
        auto const result =
            validated(atomicRowModuleOf(row, *operands, unsharedMemoryOf(), natural), FeatureSet::all());
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == ValidationErrorCode::UnsupportedProposal);
        CHECK(result.error().function == 0U);
        CHECK(result.error().instruction == 1U + operands->operandCount); // after the local.gets
    }
}

TEST_CASE("Validator.multiMemoryAtomicIndex")
{
    // An atomic's memory argument names any memory: its address type is that memory's, and an index past
    // the memories is unknown, naming it.
    using isoline::binary::AddressType;
    using isoline::binary::Opcode;
    auto const all = FeatureSet::all();
    auto const memories = std::vector { unsharedMemoryOf(), sharedMemoryOf(AddressType::I64) };
    auto const addOn = [&](uint32_t memory, isoline::binary::ValueType address) {
        return atomicModuleOf(
            memories, Opcode::I32AtomicReadModifyWriteAdd, { address, I32 }, { I32 }, memArgOf(2, memory));
    };
    CHECK(errorOf(addOn(0, I32), all) == ValidButUnsupported);
    CHECK(errorOf(addOn(0, I64), all) == ValidationErrorCode::TypeMismatch);
    CHECK(errorOf(addOn(1, I64), all) == ValidButUnsupported);
    CHECK(errorOf(addOn(1, I32), all) == ValidationErrorCode::TypeMismatch);
    auto const unknown = validated(addOn(2, I32), all);
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().code == ValidationErrorCode::UnknownMemory);
    CHECK(unknown.error().subject == 2U);
    // The memory is checked before the alignment, as check_memop does.
    CHECK(errorOf(atomicModuleOf(memories, Opcode::I32AtomicLoad, { I32 }, { I32 }, memArgOf(0, 2)), all)
          == ValidationErrorCode::UnknownMemory);
    // wait64 on memory 1 at an offset past 2^32.
    CHECK(errorOf(atomicModuleOf(memories,
                                 Opcode::MemoryAtomicWait64,
                                 { I64, I64, I64 },
                                 { I32 },
                                 memArgOf(3, 1, uint64_t { 1 } << 40U)),
                  all)
          == ValidButUnsupported);
}

TEST_CASE("Validator.unsupportedIsReportedAfterTyping")
{
    // UnsupportedProposal means "valid, not yet runnable": an invalid module that uses threads reports
    // why it is invalid, wherever the invalid part is, before or after the threads parts.
    using isoline::binary::Opcode;
    auto const all = FeatureSet::all();
    // A type error after an atomic in the same function.
    auto sameFunction =
        functionOf(FuncType { .params = { I32 }, .results = {} },
                   { 0x20, 0x00, 0xFE, 0x10, 0x02, 0x00, 0x1A, 0x42, 0x00, 0x20, 0x00, 0x6A, 0x1A });
    sameFunction.memory(unsharedMemoryOf());
    CHECK(errorOf(sameFunction, all) == ValidationErrorCode::TypeMismatch);
    // An atomic in function 0, a type error in function 1.
    auto laterFunction = ModuleBuilder {};
    laterFunction.type(FuncType { .params = { I32 }, .results = {} })
        .function(0, {}, { 0x20, 0x00, 0xFE, 0x10, 0x02, 0x00, 0x1A })
        .function(0, {}, { 0x42, 0x00, 0x1A, 0x20, 0x00, 0x50, 0x1A })
        .memory(unsharedMemoryOf());
    CHECK(errorOf(laterFunction, all) == ValidationErrorCode::TypeMismatch);
    // A shared memory, and a type error in a body.
    auto sharedAndMistyped = functionOf(FuncType {}, { 0x42, 0x00, 0x45, 0x1A });
    sharedAndMistyped.memory(sharedMemoryOf());
    CHECK(errorOf(sharedAndMistyped, all) == ValidationErrorCode::TypeMismatch);
    // A shared memory, and an export after it that is invalid.
    auto sharedAndDuplicate = voidFunctionOf({});
    sharedAndDuplicate.memory(sharedMemoryOf())
        .exportEntity("x", ExternKind::Func, 0)
        .exportEntity("x", ExternKind::Memory, 0);
    CHECK(errorOf(sharedAndDuplicate, all) == ValidationErrorCode::DuplicateExportName);
    // An atomic whose alignment is wrong reports that, not the refusal.
    CHECK(errorOf(atomicModuleOf({ sharedMemoryOf() }, Opcode::I32AtomicLoad, { I32 }, { I32 }, memArgOf(1)),
                  all)
          == ValidationErrorCode::AtomicAlignmentMustBeNatural);
    // The same module, valid, is refused only as unsupported.
    CHECK(errorOf(atomicModuleOf({ sharedMemoryOf() }, Opcode::I32AtomicLoad, { I32 }, { I32 }, memArgOf(2)),
                  all)
          == ValidButUnsupported);
}

TEST_CASE("Contract.Validator.unrunnableWithinTheDefault", "[.contract]")
{
    // An engine's unrunnable proposals are a subset of UnrunnableProposals: none may refuse a proposal every
    // engine runs, which its spec tests would then never reach.
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = isoline::validate::validateModule(isoline::binary::Module {},
                                                    FeatureSet::all(),
                                                    isoline::binary::DecodeLimits {},
                                                    isoline::validate::BodyOrder::InSectionOrder,
                                                    FeatureSet::none().with(Feature::RelaxedSimd));
    FAIL("SURVIVED: an unrunnable proposal outside UnrunnableProposals");
}
