// SPDX-License-Identifier: Apache-2.0
#pragma once

// One function per instruction the compiler compiles: a sample body for each OpcodeTable row of a feature
// moduleFeatures() holds (the compiled features and the staged ones), in a module that gives it what it
// names (a global, a table, a memory, an element and a data segment, a callee). The translation and
// optimization suites share them, so that a row added without a sample fails both.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/compiler/translation/MemoryTranslation.hpp>
#include <isoline/compiler/translation/NumericRules.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>

namespace isoline::compiler::translation::testing
{

using binary::AddressType;
using binary::FuncRef;
using binary::Limits;
using binary::MemoryType;
using binary::Opcode;
using binary::TableType;
using binary::testing::code;
using binary::testing::encodeU32;
using binary::testing::encodeU64;

/// The bytes of @p opcode: its byte, or its prefix and its sub-opcode.
inline Bytes opcodeBytes(Opcode opcode)
{
    auto const& info = isoline::binary::OpcodeTable[std::to_underlying(opcode)];
    if (info.prefix == isoline::binary::NoPrefix)
        return { static_cast<uint8_t>(info.code) };
    return code({ { info.prefix }, encodeU32(info.code) });
}

/// A load or store @p opcode of @p memory at @p offset, its alignment 0.
inline Bytes access(Opcode opcode, uint32_t memory, uint64_t offset)
{
    // A memory other than 0 sets bit 6 of the alignment and follows it with its index.
    auto const flags = memory == 0 ? Bytes { 0x00 } : code({ { 0x40 }, encodeU32(memory) });
    return code({ opcodeBytes(opcode), flags, encodeU64(offset) });
}

/// The bytes of @p opcode with its index immediates @p indices.
inline Bytes withIndices(Opcode opcode, std::initializer_list<uint32_t> indices)
{
    auto bytes = opcodeBytes(opcode);
    for (auto const index: indices)
        bytes = code({ bytes, encodeU32(index) });
    return bytes;
}

/// A body that runs threads instruction @p opcode once on memory 0 at @p address: the address, each operand a
/// zero constant, the instruction with the natural alignment it must declare, its result dropped.
/// @return The body; none when @p opcode takes no memory argument of the threads proposal.
inline std::optional<Bytes> atomicSampleOf(Opcode opcode, uint32_t address)
{
    auto const operands = binary::atomicMemoryOperandsOf(opcode);
    if (!operands)
        return std::nullopt;
    auto body = binary::testing::i32Const(static_cast<int32_t>(address));
    for (auto const kind: std::span { operands->operands }.first(operands->operandCount))
        body = code(
            { body,
              kind == binary::ValueKind::I64 ? binary::testing::i64Const(0) : binary::testing::i32Const(0) });
    body = code({ body,
                  opcodeBytes(opcode),
                  encodeU32(binary::naturalAlignmentOf(opcode).value_or(0)),
                  binary::testing::encodeU64(0) });
    return operands->result ? code({ body, binary::testing::drop() }) : body;
}

/// A module whose function 0 applies @p info's numeric instruction to its parameters, one per operand of
/// its signature, and drops each of its results: an instruction of several results (wide arithmetic) on
/// values no constant folding computes.
inline ModuleBuilder ofParameters(binary::OpcodeInfo const& info)
{
    auto const& signature = binary::signatureInfo(info.signature);
    auto type = FuncType {};
    auto body = Bytes {};
    auto const params = signature.paramKinds();
    for (auto const position: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(params.size())))
    {
        type.params.push_back(binary::ValueType { .kind = params[position] });
        body = code({ body, binary::testing::localGet(position) });
    }
    body = code({ body, opcodeBytes(info.opcode) });
    for ([[maybe_unused]] auto const result: signature.resultKinds())
        body = code({ body, binary::testing::drop() });
    auto builder = ModuleBuilder {};
    builder.type(type).function(0, {}, std::move(body));
    return builder;
}

/// ref.null func.
inline Bytes refNullFunc()
{
    return { 0xD0, 0x70 };
}

/// The memory type of @p pages pages of @p address addresses and a page of 2^@p pageSizeLog2 bytes.
inline MemoryType memoryOf(AddressType address, uint8_t pageSizeLog2 = isoline::binary::DefaultPageSizeLog2)
{
    return MemoryType { .limits = Limits { .min = 1, .max = std::nullopt, .addressType = address },
                        .pageSizeLog2 = pageSizeLog2 };
}

/// A table of funcref of @p address addresses.
inline TableType tableOf(AddressType address)
{
    return TableType { .element = FuncRef,
                       .limits = Limits { .min = 2, .max = std::nullopt, .addressType = address } };
}

/// One instruction's sample: its row and a module whose function 0 executes it.
struct OpcodeSample
{
    binary::OpcodeInfo const* info; ///< The instruction's row.
    ModuleBuilder module;           ///< The module.
};

/// Where a sample's instruction runs.
enum class Placement : uint8_t
{
    Body,   ///< In the function's body.
    InLoop, ///< In a loop, after a br_if back to it: on a path where a poll changed the countdown.
};

/// A sample of vector instruction @p info (SIMD or relaxed SIMD): each operand a zero constant of its kind
/// (an address 0), the instruction with zero immediates (alignment 0, offset 0, lane 0, the identity shuffle,
/// a zero vector), each result dropped.
inline Bytes vectorSampleOf(binary::OpcodeInfo const& info)
{
    auto zeroVector = code({ opcodeBytes(Opcode::V128Const), Bytes(16, 0x00) });
    auto const constantOf = [&](binary::ValueKind kind) {
        switch (kind)
        {
            case binary::ValueKind::I32: return binary::testing::i32Const(0);
            case binary::ValueKind::I64: return binary::testing::i64Const(0);
            case binary::ValueKind::F32: return Bytes { 0x43, 0, 0, 0, 0 };
            case binary::ValueKind::F64: return Bytes { 0x44, 0, 0, 0, 0, 0, 0, 0, 0 };
            default: return zeroVector;
        }
    };
    // A lane's scalar, by the shape its text starts with.
    auto const laneKind = [&] {
        if (info.text.starts_with("i64x2"))
            return binary::ValueKind::I64;
        if (info.text.starts_with("f32x4"))
            return binary::ValueKind::F32;
        if (info.text.starts_with("f64x2"))
            return binary::ValueKind::F64;
        return binary::ValueKind::I32;
    }();
    auto const isStore = info.text.contains("store");
    auto operands = Bytes {};
    auto immediates = Bytes {};
    auto results = std::size_t { 1 };
    switch (info.immediate)
    {
        case binary::ImmediateKind::MemArg:
            // An address, a store's vector; alignment 0, offset 0.
            operands = code({ binary::testing::i32Const(0), isStore ? zeroVector : Bytes {} });
            immediates = { 0x00, 0x00 };
            results = isStore ? 0 : 1;
            break;
        case binary::ImmediateKind::MemArgLane:
            operands = code({ binary::testing::i32Const(0), zeroVector });
            immediates = { 0x00, 0x00, 0x00 };
            results = isStore ? 0 : 1;
            break;
        case binary::ImmediateKind::LaneIndex:
            operands =
                info.text.contains("replace") ? code({ zeroVector, constantOf(laneKind) }) : zeroVector;
            immediates = { 0x00 };
            break;
        case binary::ImmediateKind::V128Const: immediates = Bytes(16, 0x00); break;
        case binary::ImmediateKind::Shuffle:
            operands = code({ zeroVector, zeroVector });
            for (auto const lane: std::views::iota(uint8_t { 0 }, uint8_t { 16 }))
                immediates.push_back(lane);
            break;
        default: {
            auto const signature = binary::signatureInfo(info.signature);
            for (auto const kind: signature.paramKinds())
                operands = code({ operands, constantOf(kind) });
            results = signature.resultKinds().size();
        }
        break;
    }
    auto body = code({ operands, opcodeBytes(info.opcode), immediates });
    for ([[maybe_unused]] auto const result: std::views::iota(std::size_t { 0 }, results))
        body = code({ body, binary::testing::drop() });
    return body;
}

/// A sample of every instruction of every feature @p features holds but GC's, in OpcodeTable order. Fails the
/// test when a compiled numeric row has no operation (numericOperationOf()).
/// @param placement Where the instruction runs.
/// @param features The features sampled: moduleFeatures(), what some target lowers, for a target-independent
///                 test; moduleFeatures(architecture) for one target's lowering, which a feature staged on
///                 the other target alone (#175: tail calls, on arm64 first) must not reach.
inline std::vector<OpcodeSample> everyCompiledOpcode(Placement placement = Placement::Body,
                                                     FeatureSet features = moduleFeatures())
{
    using binary::I32;
    using binary::testing::drop;
    using binary::testing::i32Const;
    using binary::testing::i64Const;
    using binary::testing::localGet;
    auto samples = std::map<Opcode, Bytes> {
        { Opcode::Unreachable, { 0x00 } },
        { Opcode::Nop, { 0x01 } },
        { Opcode::Block, { 0x02, 0x40, 0x0B } },
        { Opcode::Loop, { 0x03, 0x40, 0x0B } },
        { Opcode::If, code({ i32Const(0), { 0x04, 0x40, 0x05, 0x0B } }) },
        { Opcode::Else, code({ i32Const(0), { 0x04, 0x40, 0x05, 0x0B } }) },
        { Opcode::End, {} },
        { Opcode::Br, { 0x02, 0x40, 0x0C, 0x00, 0x0B } },
        { Opcode::BrIf, code({ { 0x02, 0x40 }, i32Const(0), { 0x0D, 0x00, 0x0B } }) },
        { Opcode::BrTable, code({ { 0x02, 0x40 }, i32Const(0), { 0x0E, 0x01, 0x00, 0x00, 0x0B } }) },
        { Opcode::Return, { 0x0F } },
        { Opcode::Call, code({ i32Const(0), binary::testing::call(1), drop() }) },
        { Opcode::CallIndirect, code({ i32Const(0), i32Const(0), { 0x11, 0x01, 0x00 }, drop() }) },
        { Opcode::CallRef, code({ i32Const(0), { 0xD2, 0x01, 0x14, 0x01 }, drop() }) },
        // The tail calls, each behind an if that is never taken (function 0's type is [] -> []): return_call
        // of itself, return_call_indirect through table 0 and return_call_ref of a null reference, all of
        // type 0.
        { Opcode::ReturnCall, code({ i32Const(0), { 0x04, 0x40, 0x12, 0x00, 0x0B } }) },
        { Opcode::ReturnCallIndirect,
          code({ i32Const(0), { 0x04, 0x40 }, i32Const(0), { 0x13, 0x00, 0x00, 0x0B } }) },
        { Opcode::ReturnCallRef, code({ i32Const(0), { 0x04, 0x40, 0xD0, 0x00, 0x15, 0x00, 0x0B } }) },
        // Exception handling (P5b D15): throw of tag 0 (type 0, no payload) and throw_ref of a null exnref,
        // each behind an if that is never taken; a try_table whose catch_all leaves to the block around it,
        // a call inside it, so that the call has an exception edge.
        { Opcode::Throw, code({ i32Const(0), { 0x04, 0x40, 0x08, 0x00, 0x0B } }) },
        { Opcode::ThrowRef, code({ i32Const(0), { 0x04, 0x40, 0xD0, 0x69, 0x0A, 0x0B } }) },
        { Opcode::TryTable,
          code({ { 0x02, 0x40, 0x1F, 0x40, 0x01, 0x02, 0x00 },
                 i32Const(0),
                 binary::testing::call(1),
                 drop(),
                 { 0x0B, 0x0B } }) },
        { Opcode::Drop, code({ i32Const(0), drop() }) },
        { Opcode::Select, code({ i32Const(1), i32Const(2), i32Const(0), { 0x1B }, drop() }) },
        { Opcode::SelectTyped,
          code({ i32Const(1), i32Const(2), i32Const(0), { 0x1C, 0x01, 0x7F }, drop() }) },
        { Opcode::LocalGet, code({ localGet(0), drop() }) },
        { Opcode::LocalSet, code({ i32Const(0), binary::testing::localSet(0) }) },
        { Opcode::LocalTee, code({ i32Const(0), { 0x22, 0x00 }, drop() }) },
        { Opcode::GlobalGet, code({ { 0x23, 0x00 }, drop() }) },
        { Opcode::GlobalSet, code({ i32Const(0), { 0x24, 0x00 } }) },
        { Opcode::TableGet, code({ i32Const(0), withIndices(Opcode::TableGet, { 0 }), drop() }) },
        { Opcode::TableSet, code({ i32Const(0), refNullFunc(), withIndices(Opcode::TableSet, { 0 }) }) },
        { Opcode::MemorySize, code({ withIndices(Opcode::MemorySize, { 0 }), drop() }) },
        { Opcode::MemoryGrow, code({ i32Const(1), withIndices(Opcode::MemoryGrow, { 0 }), drop() }) },
        { Opcode::I32Const, code({ i32Const(0), drop() }) },
        { Opcode::I64Const, code({ i64Const(0), drop() }) },
        { Opcode::F32Const, code({ { 0x43, 0, 0, 0, 0 }, drop() }) },
        { Opcode::F64Const, code({ { 0x44, 0, 0, 0, 0, 0, 0, 0, 0 }, drop() }) },
        { Opcode::RefNull, code({ refNullFunc(), drop() }) },
        { Opcode::RefIsNull, code({ refNullFunc(), { 0xD1 }, drop() }) },
        { Opcode::RefFunc, code({ { 0xD2, 0x01 }, drop() }) },
        { Opcode::RefAsNonNull, code({ { 0xD2, 0x01, 0xD4 }, drop() }) },
        // block { ref.func 1; br_on_null 0; drop }, and block (result funcref) { ref.func 1; br_on_non_null
        // 0; ref.null func }, drop.
        { Opcode::BrOnNull, { 0x02, 0x40, 0xD2, 0x01, 0xD5, 0x00, 0x1A, 0x0B } },
        { Opcode::BrOnNonNull,
          code({ { 0x02, 0x70, 0xD2, 0x01, 0xD6, 0x00 }, refNullFunc(), { 0x0B }, drop() }) },
        { Opcode::MemoryInit,
          code({ i32Const(0), i32Const(0), i32Const(0), withIndices(Opcode::MemoryInit, { 0, 0 }) }) },
        { Opcode::DataDrop, withIndices(Opcode::DataDrop, { 0 }) },
        { Opcode::MemoryCopy,
          code({ i32Const(0), i32Const(0), i32Const(0), withIndices(Opcode::MemoryCopy, { 0, 0 }) }) },
        { Opcode::MemoryFill,
          code({ i32Const(0), i32Const(0), i32Const(0), withIndices(Opcode::MemoryFill, { 0 }) }) },
        { Opcode::TableInit,
          code({ i32Const(0), i32Const(0), i32Const(0), withIndices(Opcode::TableInit, { 0, 0 }) }) },
        { Opcode::ElemDrop, withIndices(Opcode::ElemDrop, { 0 }) },
        { Opcode::TableCopy,
          code({ i32Const(0), i32Const(0), i32Const(0), withIndices(Opcode::TableCopy, { 0, 0 }) }) },
        { Opcode::TableGrow,
          code({ refNullFunc(), i32Const(1), withIndices(Opcode::TableGrow, { 0 }), drop() }) },
        { Opcode::TableSize, code({ withIndices(Opcode::TableSize, { 0 }), drop() }) },
        { Opcode::TableFill,
          code({ i32Const(0), refNullFunc(), i32Const(1), withIndices(Opcode::TableFill, { 0 }) }) },
    };
    // Every scalar load and store, from its row: an address, the value a store stores, the access.
    for (auto const& row: MemoryAccessTable)
    {
        auto const value = [&row] {
            switch (row.type)
            {
                case intermediate::Type::I32: return i32Const(0);
                case intermediate::Type::I64: return i64Const(0);
                case intermediate::Type::F32: return Bytes { 0x43, 0, 0, 0, 0 };
                default: return Bytes { 0x44, 0, 0, 0, 0, 0, 0, 0, 0 };
            }
        }();
        samples[row.opcode] = row.kind == AccessKind::Load
                                  ? code({ i32Const(0), access(row.opcode, 0, 0), drop() })
                                  : code({ i32Const(0), value, access(row.opcode, 0, 0) });
    }
    // Every threads instruction that takes a memory argument (atomicSampleOf()), and the fence with its
    // reserved byte.
    for (auto const& info: binary::OpcodeTable)
        if (auto sample = atomicSampleOf(info.opcode, 0))
            samples[info.opcode] = std::move(*sample);
    samples[Opcode::AtomicFence] = code({ opcodeBytes(Opcode::AtomicFence), Bytes { 0x00 } });
    // Every numeric instruction, from its operation's operand types and its signature's results.
    auto const constantOf = [](intermediate::OperandType type) {
        using intermediate::OperandType;
        switch (type)
        {
            case OperandType::I32: return i32Const(0);
            case OperandType::I64: return i64Const(0);
            case OperandType::F32: return Bytes { 0x43, 0, 0, 0, 0 };
            default: return Bytes { 0x44, 0, 0, 0, 0, 0, 0, 0, 0 };
        }
    };
    auto result = std::vector<OpcodeSample> {};
    for (auto const& info: binary::OpcodeTable)
    {
        // A GC instruction needs its types in the module: compiler/testing/GcModule.hpp samples them, for the
        // GC areas of each backend (X86_64Gc, Arm64Gc) and the engine (CompiledGc).
        if (!features.includes(info.required) || info.required.has(Feature::GarbageCollection))
            continue;
        INFO(info.text);
        auto body = Bytes {};
        if (auto const found = samples.find(info.opcode); found != samples.end())
            body = found->second;
        else if (intermediate::isVectorInstruction(info))
            body = vectorSampleOf(info);
        else
        {
            auto const operation = numericOperationOf(info.opcode);
            REQUIRE(operation.has_value());
            auto const& row = intermediate::operationRow(*operation);
            for (auto const operand: intermediate::operandSignatureRow(row.operands).fixed())
                body = code({ body, constantOf(operand) });
            body = code({ body, opcodeBytes(info.opcode) });
            // One drop per result: wide arithmetic pushes two.
            for ([[maybe_unused]] auto const resultKind: binary::signatureInfo(info.signature).resultKinds())
                body = code({ body, drop() });
        }
        if (placement == Placement::InLoop)
            body =
                code({ { 0x03, 0x40 }, localGet(0), { 0x0D, 0x00 }, body, { 0x0B } }); // loop br_if 0 … end
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = {}, .results = {} });
        builder.type(FuncType { .params = { I32 }, .results = { I32 } });
        builder.global(binary::GlobalType { .type = I32, .mutability = binary::Mutability::Var },
                       i32Const(0));
        builder.function(0, { I32 }, body);
        builder.function(1, {}, localGet(0));
        builder.table(tableOf(AddressType::I32));
        builder.memory(memoryOf(AddressType::I32));
        builder.dataCount(1);
        builder.element({ 0x01, 0x00, 0x01, 0x01 });
        builder.data({ 0x01, 0x01, 0xAA });
        if (features.has(Feature::ExceptionHandling))
            builder.tag(0);
        result.push_back(OpcodeSample { .info = &info, .module = std::move(builder) });
    }
    return result;
}

} // namespace isoline::compiler::translation::testing
