// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <ranges>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>

// One generated module per row of the opcode table, each using the row's instruction in a function
// against a context every module provides. A fixed-signature row is typed by SignatureTable, a load or
// store by MemoryAccessTable, and every other Special row by a fixture here, so a new instruction
// lands with its module. The modules are canonical: encodeModule writes each back byte for byte.

namespace isoline::binary::testing
{

/// A Special row's module: the function under test's type and its body, which uses the row's
/// instruction against the context every module provides (contextOf).
struct OpcodeRowFixture
{
    Opcode opcode;                  ///< The row the fixture exercises.
    std::vector<ValueType> params;  ///< The function's parameter types.
    std::vector<ValueType> results; ///< The function's result types.
    std::vector<uint8_t> body;      ///< Its body without the final end.
};

/// (ref null 0): a nullable reference to the context's type 0, [] -> [].
inline constexpr auto RefNullType0 = concreteRef(0, Nullable::Yes);

/// The types a GC row's context adds after the function under test's, type 1: type 2
/// `(struct (field (mut i32)) (field (mut i8)))`, type 3 `(array (mut i32))`, type 4 `(array (mut
/// funcref))` and type 5 `(array (mut i8))`, each a type section entry of its own.
inline std::vector<std::vector<uint8_t>> const& garbageCollectionContextTypes()
{
    static auto const types = std::vector<std::vector<uint8_t>> {
        { 0x5F, 0x02, 0x7F, 0x01, 0x78, 0x01 },
        { 0x5E, 0x7F, 0x01 },
        { 0x5E, 0x70, 0x01 },
        { 0x5E, 0x78, 0x01 },
    };
    return types;
}

/// Whether @p opcode is GC's, whose fixture names the types garbageCollectionContextTypes() adds.
/// @param opcode The row's instruction.
/// @return Whether its proposal is GarbageCollection.
[[nodiscard]] inline bool isGarbageCollectionRow(Opcode opcode) noexcept
{
    return opcodeInfo(opcode).proposal == Feature::GarbageCollection;
}

/// The nullable reference to the abstract heap @p heap.
[[nodiscard]] constexpr ValueType nullableReference(AbstractHeapType heap) noexcept
{
    return ValueType { .kind = ValueKind::Ref, .nullable = Nullable::Yes, .heap = { .kind = heap } };
}

/// Every Special row's fixture that is no load or store. Indices name the context: type, function,
/// table, memory, global, tag, element and data segment 0 each; locals 0, 1 and 2 are the parameters.
inline std::vector<OpcodeRowFixture> const& fixtures()
{
    static auto const table = std::vector<OpcodeRowFixture> {
        // Control instructions
        { .opcode = Opcode::Unreachable, .params = {}, .results = {}, .body = { 0x00 } },
        { .opcode = Opcode::Block, .params = {}, .results = {}, .body = { 0x02, 0x40, 0x0B } },
        { .opcode = Opcode::Loop, .params = {}, .results = {}, .body = { 0x03, 0x40, 0x0B } },
        { .opcode = Opcode::If, .params = { I32 }, .results = {}, .body = { 0x20, 0x00, 0x04, 0x40, 0x0B } },
        // A true condition, so that running the then-branch reaches the else.
        { .opcode = Opcode::Else,
          .params = {},
          .results = {},
          .body = { 0x41, 0x01, 0x04, 0x40, 0x05, 0x0B } },
        { .opcode = Opcode::Throw, .params = {}, .results = {}, .body = { 0x08, 0x00 } },
        { .opcode = Opcode::ThrowRef, .params = { ExnRef }, .results = {}, .body = { 0x20, 0x00, 0x0A } },
        { .opcode = Opcode::End, .params = {}, .results = {}, .body = { 0x02, 0x40, 0x0B } },
        { .opcode = Opcode::Br, .params = {}, .results = {}, .body = { 0x0C, 0x00 } },
        { .opcode = Opcode::BrIf, .params = { I32 }, .results = {}, .body = { 0x20, 0x00, 0x0D, 0x00 } },
        { .opcode = Opcode::BrTable,
          .params = { I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x0E, 0x00, 0x00 } },
        { .opcode = Opcode::Return, .params = {}, .results = {}, .body = { 0x0F } },
        { .opcode = Opcode::Call, .params = {}, .results = {}, .body = { 0x10, 0x00 } },
        { .opcode = Opcode::CallIndirect,
          .params = { I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x11, 0x00, 0x00 } },
        { .opcode = Opcode::ReturnCall, .params = {}, .results = {}, .body = { 0x12, 0x00 } },
        { .opcode = Opcode::ReturnCallIndirect,
          .params = { I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x13, 0x00, 0x00 } },
        { .opcode = Opcode::CallRef,
          .params = { RefNullType0 },
          .results = {},
          .body = { 0x20, 0x00, 0x14, 0x00 } },
        { .opcode = Opcode::ReturnCallRef,
          .params = { RefNullType0 },
          .results = {},
          .body = { 0x20, 0x00, 0x15, 0x00 } },
        // try_table with one clause, catch of tag 0 to label 0 (the function's).
        { .opcode = Opcode::TryTable,
          .params = {},
          .results = {},
          .body = { 0x1F, 0x40, 0x01, 0x00, 0x00, 0x00, 0x0B } },

        // Parametric instructions
        { .opcode = Opcode::Drop, .params = { I32 }, .results = {}, .body = { 0x20, 0x00, 0x1A } },
        { .opcode = Opcode::Select,
          .params = { I32, I32, I32 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0x1B } },
        { .opcode = Opcode::SelectTyped,
          .params = { I32, I32, I32 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0x1C, 0x01, 0x7F } },

        // Variable instructions
        { .opcode = Opcode::LocalGet, .params = { I32 }, .results = { I32 }, .body = { 0x20, 0x00 } },
        { .opcode = Opcode::LocalSet, .params = { I32 }, .results = {}, .body = { 0x20, 0x00, 0x21, 0x00 } },
        { .opcode = Opcode::LocalTee,
          .params = { I32 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x22, 0x00 } },
        { .opcode = Opcode::GlobalGet, .params = {}, .results = { I32 }, .body = { 0x23, 0x00 } },
        { .opcode = Opcode::GlobalSet, .params = { I32 }, .results = {}, .body = { 0x20, 0x00, 0x24, 0x00 } },

        // Table instructions
        { .opcode = Opcode::TableGet,
          .params = { I32 },
          .results = { FuncRef },
          .body = { 0x20, 0x00, 0x25, 0x00 } },
        { .opcode = Opcode::TableSet,
          .params = { I32, FuncRef },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x26, 0x00 } },
        { .opcode = Opcode::TableInit,
          .params = { I32, I32, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xFC, 0x0C, 0x00, 0x00 } },
        { .opcode = Opcode::ElemDrop, .params = {}, .results = {}, .body = { 0xFC, 0x0D, 0x00 } },
        { .opcode = Opcode::TableCopy,
          .params = { I32, I32, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xFC, 0x0E, 0x00, 0x00 } },
        { .opcode = Opcode::TableGrow,
          .params = { FuncRef, I32 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFC, 0x0F, 0x00 } },
        { .opcode = Opcode::TableSize, .params = {}, .results = { I32 }, .body = { 0xFC, 0x10, 0x00 } },
        { .opcode = Opcode::TableFill,
          .params = { I32, FuncRef, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xFC, 0x11, 0x00 } },

        // Memory instructions other than loads and stores
        { .opcode = Opcode::MemorySize, .params = {}, .results = { I32 }, .body = { 0x3F, 0x00 } },
        { .opcode = Opcode::MemoryGrow,
          .params = { I32 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x40, 0x00 } },
        { .opcode = Opcode::MemoryInit,
          .params = { I32, I32, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xFC, 0x08, 0x00, 0x00 } },
        { .opcode = Opcode::DataDrop, .params = {}, .results = {}, .body = { 0xFC, 0x09, 0x00 } },
        { .opcode = Opcode::MemoryCopy,
          .params = { I32, I32, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xFC, 0x0A, 0x00, 0x00 } },
        { .opcode = Opcode::MemoryFill,
          .params = { I32, I32, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xFC, 0x0B, 0x00 } },

        // Reference instructions
        { .opcode = Opcode::RefNull, .params = {}, .results = { FuncRef }, .body = { 0xD0, 0x70 } },
        { .opcode = Opcode::RefIsNull,
          .params = { FuncRef },
          .results = { I32 },
          .body = { 0x20, 0x00, 0xD1 } },
        { .opcode = Opcode::RefFunc, .params = {}, .results = { FuncRef }, .body = { 0xD2, 0x00 } },
        { .opcode = Opcode::RefAsNonNull,
          .params = { FuncRef },
          .results = { NonNullFuncRef },
          .body = { 0x20, 0x00, 0xD4 } },
        // Inside a block of no results, which the null branches to; the non-null reference is dropped.
        { .opcode = Opcode::BrOnNull,
          .params = { FuncRef },
          .results = {},
          .body = { 0x02, 0x40, 0x20, 0x00, 0xD5, 0x00, 0x1A, 0x0B } },
        // The non-null reference branches out as the function's result; the null falls through.
        { .opcode = Opcode::BrOnNonNull,
          .params = { FuncRef },
          .results = { NonNullFuncRef },
          .body = { 0x20, 0x00, 0xD6, 0x00, 0x00 } },
        // GC, against garbageCollectionContextTypes(): struct type 2, array types 3 (i32), 4 (funcref)
        // and 5 (i8).
        { .opcode = Opcode::RefEq,
          .params = { nullableReference(AbstractHeapType::Eq), nullableReference(AbstractHeapType::Eq) },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xD3 } },
        { .opcode = Opcode::StructNew,
          .params = { I32, I32 },
          .results = { concreteRef(2, Nullable::No) },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFB, 0x00, 0x02 } },
        { .opcode = Opcode::StructNewDefault,
          .params = {},
          .results = { concreteRef(2, Nullable::No) },
          .body = { 0xFB, 0x01, 0x02 } },
        { .opcode = Opcode::StructGet,
          .params = { concreteRef(2, Nullable::Yes) },
          .results = { I32 },
          .body = { 0x20, 0x00, 0xFB, 0x02, 0x02, 0x00 } },
        { .opcode = Opcode::StructGetS,
          .params = { concreteRef(2, Nullable::Yes) },
          .results = { I32 },
          .body = { 0x20, 0x00, 0xFB, 0x03, 0x02, 0x01 } },
        { .opcode = Opcode::StructGetU,
          .params = { concreteRef(2, Nullable::Yes) },
          .results = { I32 },
          .body = { 0x20, 0x00, 0xFB, 0x04, 0x02, 0x01 } },
        { .opcode = Opcode::StructSet,
          .params = { concreteRef(2, Nullable::Yes), I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFB, 0x05, 0x02, 0x00 } },
        { .opcode = Opcode::ArrayNew,
          .params = { I32, I32 },
          .results = { concreteRef(3, Nullable::No) },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFB, 0x06, 0x03 } },
        { .opcode = Opcode::ArrayNewDefault,
          .params = { I32 },
          .results = { concreteRef(3, Nullable::No) },
          .body = { 0x20, 0x00, 0xFB, 0x07, 0x03 } },
        { .opcode = Opcode::ArrayNewFixed,
          .params = { I32, I32 },
          .results = { concreteRef(3, Nullable::No) },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFB, 0x08, 0x03, 0x02 } },
        { .opcode = Opcode::ArrayNewData,
          .params = { I32, I32 },
          .results = { concreteRef(3, Nullable::No) },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFB, 0x09, 0x03, 0x00 } },
        { .opcode = Opcode::ArrayNewElem,
          .params = { I32, I32 },
          .results = { concreteRef(4, Nullable::No) },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFB, 0x0A, 0x04, 0x00 } },
        { .opcode = Opcode::ArrayGet,
          .params = { concreteRef(3, Nullable::Yes), I32 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFB, 0x0B, 0x03 } },
        { .opcode = Opcode::ArrayGetS,
          .params = { concreteRef(5, Nullable::Yes), I32 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFB, 0x0C, 0x05 } },
        { .opcode = Opcode::ArrayGetU,
          .params = { concreteRef(5, Nullable::Yes), I32 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFB, 0x0D, 0x05 } },
        { .opcode = Opcode::ArraySet,
          .params = { concreteRef(3, Nullable::Yes), I32, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xFB, 0x0E, 0x03 } },
        { .opcode = Opcode::ArrayLen,
          .params = { nullableReference(AbstractHeapType::Array) },
          .results = { I32 },
          .body = { 0x20, 0x00, 0xFB, 0x0F } },
        { .opcode = Opcode::ArrayFill,
          .params = { concreteRef(3, Nullable::Yes), I32, I32, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0x20, 0x03, 0xFB, 0x10, 0x03 } },
        { .opcode = Opcode::ArrayCopy,
          .params = { concreteRef(3, Nullable::Yes), I32, concreteRef(3, Nullable::Yes), I32, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0x20, 0x03, 0x20, 0x04, 0xFB, 0x11, 0x03, 0x03 } },
        { .opcode = Opcode::ArrayInitData,
          .params = { concreteRef(3, Nullable::Yes), I32, I32, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0x20, 0x03, 0xFB, 0x12, 0x03, 0x00 } },
        { .opcode = Opcode::ArrayInitElem,
          .params = { concreteRef(4, Nullable::Yes), I32, I32, I32 },
          .results = {},
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0x20, 0x03, 0xFB, 0x13, 0x04, 0x00 } },
        { .opcode = Opcode::RefTest,
          .params = { nullableReference(AbstractHeapType::Any) },
          .results = { I32 },
          .body = { 0x20, 0x00, 0xFB, 0x14, 0x02 } },
        { .opcode = Opcode::RefTestNull,
          .params = { nullableReference(AbstractHeapType::Any) },
          .results = { I32 },
          .body = { 0x20, 0x00, 0xFB, 0x15, 0x02 } },
        { .opcode = Opcode::RefCast,
          .params = { nullableReference(AbstractHeapType::Any) },
          .results = { concreteRef(2, Nullable::No) },
          .body = { 0x20, 0x00, 0xFB, 0x16, 0x02 } },
        { .opcode = Opcode::RefCastNull,
          .params = { nullableReference(AbstractHeapType::Any) },
          .results = { concreteRef(2, Nullable::Yes) },
          .body = { 0x20, 0x00, 0xFB, 0x17, 0x02 } },
        // From anyref to (ref 2), flags 0b01: a struct of type 2 branches out as the function's result,
        // anything else falls through to it.
        { .opcode = Opcode::BrOnCast,
          .params = { nullableReference(AbstractHeapType::Any) },
          .results = { nullableReference(AbstractHeapType::Any) },
          .body = { 0x20, 0x00, 0xFB, 0x18, 0x01, 0x00, 0x6E, 0x02 } },
        { .opcode = Opcode::BrOnCastFail,
          .params = { nullableReference(AbstractHeapType::Any) },
          .results = { nullableReference(AbstractHeapType::Any) },
          .body = { 0x20, 0x00, 0xFB, 0x19, 0x01, 0x00, 0x6E, 0x02 } },
        { .opcode = Opcode::AnyConvertExtern,
          .params = { ExternRef },
          .results = { nullableReference(AbstractHeapType::Any) },
          .body = { 0x20, 0x00, 0xFB, 0x1A } },
        { .opcode = Opcode::ExternConvertAny,
          .params = { nullableReference(AbstractHeapType::Any) },
          .results = { ExternRef },
          .body = { 0x20, 0x00, 0xFB, 0x1B } },
        { .opcode = Opcode::RefI31,
          .params = { I32 },
          .results = { ValueType {
              .kind = ValueKind::Ref, .nullable = Nullable::No, .heap = { .kind = AbstractHeapType::I31 } } },
          .body = { 0x20, 0x00, 0xFB, 0x1C } },
        { .opcode = Opcode::I31GetS,
          .params = { nullableReference(AbstractHeapType::I31) },
          .results = { I32 },
          .body = { 0x20, 0x00, 0xFB, 0x1D } },
        { .opcode = Opcode::I31GetU,
          .params = { nullableReference(AbstractHeapType::I31) },
          .results = { I32 },
          .body = { 0x20, 0x00, 0xFB, 0x1E } },

        // Threads: notify and both waits, each naturally aligned at offset 0 (the atomic accesses are
        // fixtureOfAtomic's, the fence fixtureOfSignature's).
        { .opcode = Opcode::MemoryAtomicNotify,
          .params = { I32, I32 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x20, 0x01, 0xFE, 0x00, 0x02, 0x00 } },
        { .opcode = Opcode::MemoryAtomicWait32,
          .params = { I32, I32, I64 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xFE, 0x01, 0x02, 0x00 } },
        { .opcode = Opcode::MemoryAtomicWait64,
          .params = { I32, I64, I64 },
          .results = { I32 },
          .body = { 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xFE, 0x02, 0x03, 0x00 } },
    };
    return table;
}

/// Whether @p opcode is the threads proposal's, which the binary format's suites take from P21 Task 1 on
/// and validation and execution from later tasks.
/// @param opcode The row's instruction.
/// @return Whether its proposal is Threads.
[[nodiscard]] inline bool isThreadsRow(Opcode opcode) noexcept
{
    return opcodeInfo(opcode).proposal == Feature::Threads;
}

/// The bytes of @p row's opcode: its prefix, if any, then its code.
[[nodiscard]] inline std::vector<uint8_t> opcodeBytes(OpcodeInfo const& row)
{
    if (row.prefix == NoPrefix)
        return { static_cast<uint8_t>(row.code) };
    auto bytes = std::vector<uint8_t> { row.prefix };
    std::ranges::copy(encodeU32(row.code), std::back_inserter(bytes));
    return bytes;
}

/// The zero immediate of a fixed-signature row's @p kind: a constant of zero, the zero vector, the
/// shuffle that picks lane 0 throughout, or lane index 0, each valid for every row of its kind.
[[nodiscard]] inline std::vector<uint8_t> zeroImmediate(ImmediateKind kind)
{
    switch (kind)
    {
        case ImmediateKind::I32Const:
        case ImmediateKind::I64Const:
        case ImmediateKind::LaneIndex:
        case ImmediateKind::ReservedByte: return { 0x00 };
        case ImmediateKind::F32Const: return std::vector<uint8_t>(4, 0x00);
        case ImmediateKind::F64Const: return std::vector<uint8_t>(8, 0x00);
        case ImmediateKind::V128Const:
        case ImmediateKind::Shuffle: return std::vector<uint8_t>(16, 0x00);
        default: return {};
    }
}

/// The value type of a number or vector @p kind.
[[nodiscard]] inline ValueType valueTypeOf(ValueKind kind)
{
    return ValueType { .kind = kind };
}

/// The fixture of a row SignatureTable types: its parameters as locals 0.., then the instruction
/// with a zero immediate, whose results are the function's.
[[nodiscard]] inline OpcodeRowFixture fixtureOfSignature(OpcodeInfo const& row)
{
    auto const& signature = signatureInfo(row.signature);
    auto fixture = OpcodeRowFixture { .opcode = row.opcode, .params = {}, .results = {}, .body = {} };
    for (auto const kind: signature.paramKinds())
    {
        fixture.body.push_back(0x20);
        std::ranges::copy(encodeU32(static_cast<uint32_t>(fixture.params.size())),
                          std::back_inserter(fixture.body));
        fixture.params.push_back(valueTypeOf(kind));
    }
    for (auto const kind: signature.resultKinds())
        fixture.results.push_back(valueTypeOf(kind));
    std::ranges::copy(opcodeBytes(row), std::back_inserter(fixture.body));
    std::ranges::copy(zeroImmediate(row.immediate), std::back_inserter(fixture.body));
    return fixture;
}

/// The fixture of a load or store: an i32 address, the value a store or a lane access takes, then the
/// instruction at its natural alignment, offset 0 and (a lane access) lane 0.
[[nodiscard]] inline OpcodeRowFixture fixtureOfAccess(OpcodeInfo const& row, MemoryAccess const& access)
{
    auto const isLoad = access.access == MemoryAccessKind::Load;
    auto const takesValue = !isLoad || access.shape == VectorShape::Lane;
    auto fixture =
        OpcodeRowFixture { .opcode = row.opcode, .params = { I32 }, .results = {}, .body = { 0x20, 0x00 } };
    if (takesValue)
    {
        fixture.params.push_back(valueTypeOf(access.value));
        fixture.body.insert(fixture.body.end(), { 0x20, 0x01 });
    }
    if (isLoad)
        fixture.results.push_back(valueTypeOf(access.value));
    std::ranges::copy(opcodeBytes(row), std::back_inserter(fixture.body));
    std::ranges::copy(encodeU32(access.naturalAlignment()), std::back_inserter(fixture.body));
    fixture.body.push_back(0x00); // offset
    if (row.immediate == ImmediateKind::MemArgLane)
        fixture.body.push_back(0x00); // lane
    return fixture;
}

/// The fixture of an atomic load, store or read-modify-write: an i32 address, the operands the operation
/// takes (a compare-exchange's expected value, then its replacement), then the instruction at its natural
/// alignment and offset 0.
[[nodiscard]] inline OpcodeRowFixture fixtureOfAtomic(OpcodeInfo const& row, AtomicAccessRow const& atomic)
{
    auto const& operation = atomicOperationRow(atomic.operation);
    auto fixture =
        OpcodeRowFixture { .opcode = row.opcode, .params = { I32 }, .results = {}, .body = { 0x20, 0x00 } };
    for ([[maybe_unused]] auto const operand: std::views::iota(0U, unsigned { operation.valueOperands }))
    {
        fixture.body.push_back(0x20);
        fixture.body.push_back(static_cast<uint8_t>(fixture.params.size()));
        fixture.params.push_back(atomic.value);
    }
    if (operation.valueResults != 0)
        fixture.results.push_back(atomic.value);
    std::ranges::copy(opcodeBytes(row), std::back_inserter(fixture.body));
    std::ranges::copy(encodeU32(atomic.naturalAlignment()), std::back_inserter(fixture.body));
    fixture.body.push_back(0x00); // offset
    return fixture;
}

/// The module of @p fixture: the context every fixture may name, index 0 of each kind, and the
/// function under test, function 1 of type 1; a GC row's context adds garbageCollectionContextTypes().
[[nodiscard]] inline ModuleBuilder moduleOf(OpcodeRowFixture const& fixture)
{
    constexpr auto PassiveFuncRefsOfFunction0 = std::array<uint8_t, 4> { 0x01, 0x00, 0x01, 0x00 };
    constexpr auto PassiveEmptyData = std::array<uint8_t, 2> { 0x01, 0x00 };
    auto const onePage = Limits { .min = 1, .max = std::nullopt, .addressType = AddressType::I32 };
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = fixture.params, .results = fixture.results })
        .function(0, {}, {})
        .function(1, {}, fixture.body)
        .table(TableType { .element = FuncRef, .limits = onePage })
        .memory(onePage)
        .global(GlobalType { .type = I32, .mutability = Mutability::Var }, { 0x41, 0x00 })
        .tag(0)
        .element({ PassiveFuncRefsOfFunction0.begin(), PassiveFuncRefsOfFunction0.end() })
        .dataCount(1)
        .data({ PassiveEmptyData.begin(), PassiveEmptyData.end() });
    if (isGarbageCollectionRow(fixture.opcode))
        for (auto const& type: garbageCollectionContextTypes())
            builder.typeEntry(type);
    return builder;
}

/// moduleOf(@p fixture) with its types in one recursion group: a GC row's function type names the context's
/// GC types (garbageCollectionContextTypes()), which moduleOf() appends after it, a forward reference only a
/// recursion group admits. The decoding suites read moduleOf()'s; validation needs this one (the reference
/// interpreter's suite and the compiler's translation suite).
[[nodiscard]] inline ModuleBuilder recursiveModuleOf(OpcodeRowFixture const& fixture)
{
    auto const vectorOf = [](std::vector<ValueType> const& types) {
        auto bytes = encodeU32(static_cast<uint32_t>(types.size()));
        for (auto const& type: types)
            std::ranges::copy(encodeValueType(type), std::back_inserter(bytes));
        return bytes;
    };
    auto const& context = garbageCollectionContextTypes();
    auto group =
        std::vector<uint8_t> { 0x4E, static_cast<uint8_t>(2 + context.size()), 0x60, 0x00, 0x00, 0x60 };
    std::ranges::copy(vectorOf(fixture.params), std::back_inserter(group));
    std::ranges::copy(vectorOf(fixture.results), std::back_inserter(group));
    for (auto const& type: context)
        std::ranges::copy(type, std::back_inserter(group));
    constexpr auto PassiveFuncRefsOfFunction0 = std::array<uint8_t, 4> { 0x01, 0x00, 0x01, 0x00 };
    constexpr auto PassiveEmptyData = std::array<uint8_t, 2> { 0x01, 0x00 };
    auto const onePage = Limits { .min = 1, .max = std::nullopt };
    auto builder = ModuleBuilder {};
    builder.typeEntry(group)
        .function(0, {}, {})
        .function(1, {}, fixture.body)
        .table(TableType { .element = FuncRef, .limits = onePage })
        .memory(onePage)
        .global(GlobalType { .type = I32, .mutability = Mutability::Var }, { 0x41, 0x00 })
        .tag(0)
        .element({ PassiveFuncRefsOfFunction0.begin(), PassiveFuncRefsOfFunction0.end() })
        .dataCount(1)
        .data({ PassiveEmptyData.begin(), PassiveEmptyData.end() });
    return builder;
}

/// The fixture that exercises @p row; a Special row without one fails the running test case.
[[nodiscard]] inline OpcodeRowFixture fixtureOf(OpcodeInfo const& row)
{
    if (row.signature != OpcodeSignature::Special)
        return fixtureOfSignature(row);
    if (auto const* access = memoryAccessOf(row.opcode))
        return fixtureOfAccess(row, *access);
    if (auto const* atomic = atomicAccessOf(row.opcode))
        return fixtureOfAtomic(row, *atomic);
    auto const& table = fixtures();
    auto const fixture = std::ranges::find(table, row.opcode, &OpcodeRowFixture::opcode);
    REQUIRE(fixture != table.end());
    return *fixture;
}

/// One module per row of OpcodeTable, in its order: moduleOf(fixtureOf(row)), built.
/// @return The modules' bytes.
[[nodiscard]] inline std::vector<std::vector<std::byte>> opcodeRowModules()
{
    auto modules = std::vector<std::vector<std::byte>> {};
    modules.reserve(OpcodeTable.size());
    for (auto const& row: OpcodeTable)
        modules.push_back(moduleOf(fixtureOf(row)).build());
    return modules;
}

} // namespace isoline::binary::testing
