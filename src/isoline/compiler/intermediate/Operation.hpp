// SPDX-License-Identifier: Apache-2.0
#pragma once

// The vocabulary of the compiler's SSA intermediate representation, as data: its value types, the
// effects an operation may have, and the rows of Operations.def with the operand, result and immediate
// tables they name. The verifier checks instructions against these rows and the Printer renders them
// from them, so adding an operation is adding a row to Operations.def.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/GcHeapView.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::intermediate
{

/// The type of an SSA value.
enum class Type : uint8_t
{
    I32,     ///< A 32-bit integer.
    I64,     ///< A 64-bit integer.
    F32,     ///< A 32-bit float.
    F64,     ///< A 64-bit float.
    Ref,     ///< A reference, as one 64-bit word: kind | heap.kind << 8 | address << 32.
    Pointer, ///< A host address: a guarded effective address, a memory's base, a table element's place.
    V128, ///< A 128-bit vector (P5b Decision D4): Float class, 16 bytes in a spill slot or a stack argument.
};

/// The last Type enumerator, for checking TypeTable's size.
inline constexpr auto LastType = Type::V128;

/// One value type: its name in the Printer's text, and its width.
struct TypeRow
{
    Type type;             ///< The type; equal to the row's index.
    std::string_view name; ///< How the Printer spells it.
    uint8_t bytes;         ///< Its width.
};

/// Every value type, in Type order.
inline constexpr auto TypeTable = std::to_array<TypeRow>({
    { .type = Type::I32, .name = "i32", .bytes = 4 },
    { .type = Type::I64, .name = "i64", .bytes = 8 },
    { .type = Type::F32, .name = "f32", .bytes = 4 },
    { .type = Type::F64, .name = "f64", .bytes = 8 },
    { .type = Type::Ref, .name = "ref", .bytes = 8 },
    { .type = Type::Pointer, .name = "ptr", .bytes = 8 },
    { .type = Type::V128, .name = "v128", .bytes = 16 },
});

/// A set of Types: bit t is set when Type t is in it.
using TypeMask = uint8_t;

/// The set holding @p type alone.
/// @param type A Type enumerator.
/// @return Its bit.
[[nodiscard]] constexpr TypeMask maskOf(Type type) noexcept
{
    return static_cast<TypeMask>(1U << std::to_underlying(type));
}

/// Every Type.
inline constexpr auto AnyType = static_cast<TypeMask>((1U << TypeTable.size()) - 1);
/// The types of an index into a 32- or 64-bit memory or table: I32 and I64.
inline constexpr auto IndexTypes = static_cast<TypeMask>(maskOf(Type::I32) | maskOf(Type::I64));
/// The numeric types, which guest memory holds: I32, I64, F32 and F64.
inline constexpr auto NumberTypes = static_cast<TypeMask>(IndexTypes | maskOf(Type::F32) | maskOf(Type::F64));
/// The types a WebAssembly value takes once compiled: the numeric types, Ref and V128.
inline constexpr auto WasmTypes = static_cast<TypeMask>(NumberTypes | maskOf(Type::Ref) | maskOf(Type::V128));
/// The types a store writes to guest memory: the numeric types and V128.
inline constexpr auto StoredTypes = static_cast<TypeMask>(NumberTypes | maskOf(Type::V128));
/// The scalar types of a vector's lanes: what extractLane gives and replaceLane takes (P5b Task 18).
inline constexpr auto LaneTypes = NumberTypes;
/// The float types: f32x4's and f64x2's lanes, which canonicalizeNanVector names.
inline constexpr auto FloatTypes = static_cast<TypeMask>(maskOf(Type::F32) | maskOf(Type::F64));

/// Whether @p mask holds @p type.
[[nodiscard]] constexpr bool holds(TypeMask mask, Type type) noexcept
{
    return (mask & maskOf(type)) != 0;
}

/// Whether @p type is a float type.
[[nodiscard]] constexpr bool isFloat(Type type) noexcept
{
    return type == Type::F32 || type == Type::F64;
}

/// A value of the execution or instance context that generated code keeps as an SSA value: what the
/// `field` immediate of loadContext and storeContext names. The rows of ContextValueTable.
enum class ContextValue : uint8_t
{
    StepCountdown, ///< The steps left of the lent budget (ExecutionState::stepsLeft).
    Memory0Base,   ///< Memory 0's base address.
    Memory0Bound,  ///< Memory 0's size in bytes.
};

/// The last ContextValue enumerator, for checking ContextValueTable's size.
inline constexpr auto LastContextValue = ContextValue::Memory0Bound;

/// Whether generated code may write a context value back.
enum class ContextAccess : uint8_t
{
    ReadOnly,  ///< Loaded only: the runtime owns it.
    ReadWrite, ///< Loaded and stored back (storeContext).
};

/// One context value: its name in the Printer's text, its type and whether it is stored back.
struct ContextValueRow
{
    ContextValue value;    ///< The value; equal to the row's index.
    std::string_view name; ///< How the Printer names it.
    Type type;             ///< Its type, which loadContext's `type` and storeContext's operand must be.
    ContextAccess access;  ///< Whether storeContext may write it.
};

/// Every context value, in ContextValue order.
inline constexpr auto ContextValueTable = std::to_array<ContextValueRow>({
    { .value = ContextValue::StepCountdown,
      .name = "step_countdown",
      .type = Type::I64,
      .access = ContextAccess::ReadWrite },
    { .value = ContextValue::Memory0Base,
      .name = "memory0_base",
      .type = Type::Pointer,
      .access = ContextAccess::ReadOnly },
    { .value = ContextValue::Memory0Bound,
      .name = "memory0_bound",
      .type = Type::I64,
      .access = ContextAccess::ReadOnly },
});

/// What an operation does besides computing its results: the column the passes and the selector read
/// to decide what may be removed, reordered or merged.
enum class Effect : uint8_t
{
    Pure,         ///< Nothing: removable when unused, freely movable.
    MayTrap,      ///< May trap: never removed, never moved across another effect but Pure.
    ReadsMemory,  ///< Reads guest memory, a table, a global or a context slot.
    WritesMemory, ///< Writes guest memory, a table, a global or a context slot.
    ReadsContext, ///< Reads a value of the execution or instance context, invalidated only by a Call.
    Call,         ///< Calls a function or a stub: reads and writes everything, may trap.
    /// A sequentially consistent access or fence of a shared memory, or a read of its length (D4): reads and
    /// writes memory, and is never removed, reordered across another memory effect, or merged. Another
    /// agent's grow may become visible at it, so translation reloads the shared memories' bounds after it.
    Atomic,
    /// Touches the execution budget or the frame accounting (poll, enterFrame, leaveFrame,
    /// storeContext): never removed, reordered across another, or merged.
    Poll,
    Control, ///< Ends its block: a terminator.
};

/// The type an operand must have.
enum class OperandType : uint8_t
{
    I32,            ///< Type::I32.
    I64,            ///< Type::I64.
    F32,            ///< Type::F32.
    F64,            ///< Type::F64.
    Ref,            ///< Type::Ref.
    Pointer,        ///< Type::Pointer.
    V128,           ///< Type::V128.
    Integer,        ///< I32 or I64: an index into a 32- or 64-bit memory or table.
    Float,          ///< F32 or F64.
    Number,         ///< I32, I64, F32 or F64: a vector lane's scalar (LaneTypes).
    Any,            ///< Any type.
    Wasm,           ///< A type a WebAssembly value takes: a numeric type or Ref (WasmTypes).
    SameAsOperand0, ///< The type of the instruction's first operand.
};

/// Whether an operand list ends after its fixed operands.
enum class OperandTail : uint8_t
{
    Fixed,    ///< Exactly the fixed operands.
    Variadic, ///< The fixed operands, then any number of further values of any type.
};

/// The operand lists of Operations.def's Operands column: the rows of OperandSignatureTable, in order.
enum class OperandSignature : uint8_t
{
    None,           ///< No operands.
    I32,            ///< One I32.
    I64,            ///< One I64.
    F32,            ///< One F32.
    F64,            ///< One F64.
    Ref,            ///< One Ref.
    Pointer,        ///< One Pointer.
    Integer,        ///< One I32 or I64.
    Float,          ///< One F32 or F64.
    Any,            ///< One value of any type.
    Wasm,           ///< One WebAssembly value: a numeric type or Ref.
    I32I32,         ///< Two I32.
    I64I64,         ///< Two I64.
    I64I64I64I64,   ///< Four I64: two 128-bit values, each its low half, then its high half.
    F32F32,         ///< Two F32.
    F64F64,         ///< Two F64.
    Select,         ///< Two values of one type, then an I32 condition.
    Store,          ///< A Pointer, then the value stored.
    StoreReference, ///< A Pointer, then the Ref stored.
    CheckMemory,    ///< The index (I32 or I64), the memory's base (Pointer) and bound (I64).
    IndexBase,      ///< The index (I32 or I64), then the memory's base (Pointer).
    /// The index (I32 or I64), the memory's base (Pointer), then the pointer of the dominating guard whose
    /// clamped index it takes (clampAddress).
    IndexBaseGuard,
    Base,              ///< A memory's base (Pointer): an address no guard returned, which no access takes.
    RefIndex,          ///< A Ref, then an index (I32 or I64): a trap's subject.
    PointerIndex,      ///< A Pointer, then an index (I32 or I64): a trap's subject.
    Variadic,          ///< Any number of values.
    PointerVariadic,   ///< A Pointer, then any number of values.
    ConditionVariadic, ///< An I32 condition or index, then any number of values.
    CompareExchange,   ///< A Pointer, then the expected and the replacement value (I32 or I64 each).
    CountdownFlag,     ///< The step countdown (I64), then the interrupt flag's address (Pointer).
    V128,              ///< One V128.
    V128V128,          ///< Two V128.
    V128V128V128,      ///< Three V128.
    V128I32,           ///< A V128, then an I32: a shift's count.
    V128Number,        ///< A V128, then a lane's scalar: replaceLane.
    PointerV128,       ///< A Pointer, then a V128: a lane's load or store.
    /// A heap address (HeapBase's, or CheckArrayIndex's), then the GC object it reaches: a field's load, an
    /// array's length, a cast's test (P20b).
    PointerRef,
    RefRef, ///< Two Refs: ref.eq's.
    /// A heap base, the array, then the element's I32 index: checkArrayIndex (P20b).
    PointerRefI32,
    /// A heap address, the GC object, then the value stored, a WebAssembly value: storeField (P20b).
    PointerRefWasm,
    /// A heap base, the destination array, its I32 offset, the source array, its I32 offset, then the I32
    /// count: copyArrayInline (P20b).
    ArrayCopy,
};

/// The last OperandSignature enumerator, for checking OperandSignatureTable's size.
inline constexpr auto LastOperandSignature = OperandSignature::ArrayCopy;

/// One operand list: its fixed operands' types, and whether further values follow.
///
/// Fixed-size storage with a count keeps the table a constant; fixed() views the used part.
struct OperandSignatureRow
{
    OperandSignature signature;            ///< The list; equal to the row's index.
    std::array<OperandType, 6> types {};   ///< The fixed operands' types, first operand first.
    uint8_t count = 0;                     ///< How many of types are used.
    OperandTail tail = OperandTail::Fixed; ///< Whether further values follow them.

    /// The fixed operands' types.
    /// @return The first count entries of types.
    [[nodiscard]] constexpr std::span<OperandType const> fixed() const noexcept
    {
        return std::span { types }.first(count);
    }
};

/// Every operand list, in OperandSignature order.
inline constexpr auto OperandSignatureTable = std::to_array<OperandSignatureRow>({
    { .signature = OperandSignature::None },
    { .signature = OperandSignature::I32, .types = { OperandType::I32 }, .count = 1 },
    { .signature = OperandSignature::I64, .types = { OperandType::I64 }, .count = 1 },
    { .signature = OperandSignature::F32, .types = { OperandType::F32 }, .count = 1 },
    { .signature = OperandSignature::F64, .types = { OperandType::F64 }, .count = 1 },
    { .signature = OperandSignature::Ref, .types = { OperandType::Ref }, .count = 1 },
    { .signature = OperandSignature::Pointer, .types = { OperandType::Pointer }, .count = 1 },
    { .signature = OperandSignature::Integer, .types = { OperandType::Integer }, .count = 1 },
    { .signature = OperandSignature::Float, .types = { OperandType::Float }, .count = 1 },
    { .signature = OperandSignature::Any, .types = { OperandType::Any }, .count = 1 },
    { .signature = OperandSignature::Wasm, .types = { OperandType::Wasm }, .count = 1 },
    { .signature = OperandSignature::I32I32, .types = { OperandType::I32, OperandType::I32 }, .count = 2 },
    { .signature = OperandSignature::I64I64, .types = { OperandType::I64, OperandType::I64 }, .count = 2 },
    { .signature = OperandSignature::I64I64I64I64,
      .types = { OperandType::I64, OperandType::I64, OperandType::I64, OperandType::I64 },
      .count = 4 },
    { .signature = OperandSignature::F32F32, .types = { OperandType::F32, OperandType::F32 }, .count = 2 },
    { .signature = OperandSignature::F64F64, .types = { OperandType::F64, OperandType::F64 }, .count = 2 },
    { .signature = OperandSignature::Select,
      .types = { OperandType::Any, OperandType::SameAsOperand0, OperandType::I32 },
      .count = 3 },
    { .signature = OperandSignature::Store, .types = { OperandType::Pointer, OperandType::Any }, .count = 2 },
    { .signature = OperandSignature::StoreReference,
      .types = { OperandType::Pointer, OperandType::Ref },
      .count = 2 },
    { .signature = OperandSignature::CheckMemory,
      .types = { OperandType::Integer, OperandType::Pointer, OperandType::I64 },
      .count = 3 },
    { .signature = OperandSignature::IndexBase,
      .types = { OperandType::Integer, OperandType::Pointer },
      .count = 2 },
    { .signature = OperandSignature::IndexBaseGuard,
      .types = { OperandType::Integer, OperandType::Pointer, OperandType::Pointer },
      .count = 3 },
    { .signature = OperandSignature::Base, .types = { OperandType::Pointer }, .count = 1 },
    { .signature = OperandSignature::RefIndex,
      .types = { OperandType::Ref, OperandType::Integer },
      .count = 2 },
    { .signature = OperandSignature::PointerIndex,
      .types = { OperandType::Pointer, OperandType::Integer },
      .count = 2 },
    { .signature = OperandSignature::Variadic, .tail = OperandTail::Variadic },
    { .signature = OperandSignature::PointerVariadic,
      .types = { OperandType::Pointer },
      .count = 1,
      .tail = OperandTail::Variadic },
    { .signature = OperandSignature::ConditionVariadic,
      .types = { OperandType::I32 },
      .count = 1,
      .tail = OperandTail::Variadic },
    { .signature = OperandSignature::CompareExchange,
      .types = { OperandType::Pointer, OperandType::Integer, OperandType::Integer },
      .count = 3 },
    { .signature = OperandSignature::CountdownFlag,
      .types = { OperandType::I64, OperandType::Pointer },
      .count = 2 },
    { .signature = OperandSignature::V128, .types = { OperandType::V128 }, .count = 1 },
    { .signature = OperandSignature::V128V128,
      .types = { OperandType::V128, OperandType::V128 },
      .count = 2 },
    { .signature = OperandSignature::V128V128V128,
      .types = { OperandType::V128, OperandType::V128, OperandType::V128 },
      .count = 3 },
    { .signature = OperandSignature::V128I32, .types = { OperandType::V128, OperandType::I32 }, .count = 2 },
    { .signature = OperandSignature::V128Number,
      .types = { OperandType::V128, OperandType::Number },
      .count = 2 },
    { .signature = OperandSignature::PointerV128,
      .types = { OperandType::Pointer, OperandType::V128 },
      .count = 2 },
    { .signature = OperandSignature::PointerRef,
      .types = { OperandType::Pointer, OperandType::Ref },
      .count = 2 },
    { .signature = OperandSignature::RefRef, .types = { OperandType::Ref, OperandType::Ref }, .count = 2 },
    { .signature = OperandSignature::PointerRefI32,
      .types = { OperandType::Pointer, OperandType::Ref, OperandType::I32 },
      .count = 3 },
    { .signature = OperandSignature::PointerRefWasm,
      .types = { OperandType::Pointer, OperandType::Ref, OperandType::Wasm },
      .count = 3 },
    { .signature = OperandSignature::ArrayCopy,
      .types = { OperandType::Pointer,
                 OperandType::Ref,
                 OperandType::I32,
                 OperandType::Ref,
                 OperandType::I32,
                 OperandType::I32 },
      .count = 6 },
});

/// What results an operation has.
enum class ResultRule : uint8_t
{
    None,           ///< None.
    SameAsOperand0, ///< One, of its first operand's type.
    I32,            ///< One I32.
    I64,            ///< One I64.
    F32,            ///< One F32.
    F64,            ///< One F64.
    Ref,            ///< One Ref.
    Pointer,        ///< One Pointer.
    V128,           ///< One V128.
    FromImmediate,  ///< One, of the Type its `type` immediate names.
    /// Any number, of any types: a call's, which its callee's type gives; or wide arithmetic's two I64, a
    /// 128-bit value's low half and then its high half, which its WebAssembly instruction's signature gives.
    Multiple,
};

/// How a load widens a narrower access to its result.
enum class Extension : uint8_t
{
    Zero, ///< Zero-extends; also every full-width access, which has nothing to extend.
    Sign, ///< Sign-extends.
};

/// The last Extension enumerator, for the range of an Extension immediate.
inline constexpr auto LastExtension = Extension::Sign;

/// What is known of a reference's nullness where checkFunctionReference reads it: its `nullness` immediate.
enum class Nullness : uint8_t
{
    MaybeNull, ///< Nothing: the check tests the kind byte and traps on a null.
    /// Not null: every path to the check passed a br_on_null's fall-through or a ref.as_non_null of the same
    /// value, so its trap never fires and need not be emitted.
    NonNull,
};

/// The last Nullness enumerator, for the range of a Nullness immediate.
inline constexpr auto LastNullness = Nullness::NonNull;

/// What a vector load does with the bytes it reads (P5b Task 18): the loadVector's `vector_load` immediate,
/// one enumerator per form of binary::VectorShape a load takes, by width and extension.
enum class VectorLoad : uint8_t
{
    Plain,       ///< 16 bytes, the vector: v128.load.
    Splat8,      ///< One byte, into every 8-bit lane.
    Splat16,     ///< 2 bytes, into every 16-bit lane.
    Splat32,     ///< 4 bytes, into every 32-bit lane.
    Splat64,     ///< 8 bytes, into both 64-bit lanes.
    Zero32,      ///< 4 bytes into the lowest 32-bit lane, the others 0.
    Zero64,      ///< 8 bytes into the lower 64-bit lane, the other 0.
    Extend8x8S,  ///< 8 bytes, each sign-extended into a 16-bit lane.
    Extend8x8U,  ///< 8 bytes, each zero-extended into a 16-bit lane.
    Extend16x4S, ///< Four 16-bit values, each sign-extended into a 32-bit lane.
    Extend16x4U, ///< Four 16-bit values, each zero-extended into a 32-bit lane.
    Extend32x2S, ///< Two 32-bit values, each sign-extended into a 64-bit lane.
    Extend32x2U, ///< Two 32-bit values, each zero-extended into a 64-bit lane.
};

/// The last VectorLoad enumerator, for checking VectorLoadTable's size.
inline constexpr auto LastVectorLoad = VectorLoad::Extend32x2U;

/// One VectorLoad: its name in the Printer's text, and the bytes it reads.
struct VectorLoadRow
{
    VectorLoad load;       ///< The form; equal to the row's index.
    std::string_view name; ///< How the Printer names it.
    uint8_t bytes;         ///< The bytes it reads: what its loadVector's `size` immediate must be.
};

/// Every VectorLoad, in enumerator order.
inline constexpr auto VectorLoadTable = std::to_array<VectorLoadRow>({
    { .load = VectorLoad::Plain, .name = "plain", .bytes = 16 },
    { .load = VectorLoad::Splat8, .name = "splat8", .bytes = 1 },
    { .load = VectorLoad::Splat16, .name = "splat16", .bytes = 2 },
    { .load = VectorLoad::Splat32, .name = "splat32", .bytes = 4 },
    { .load = VectorLoad::Splat64, .name = "splat64", .bytes = 8 },
    { .load = VectorLoad::Zero32, .name = "zero32", .bytes = 4 },
    { .load = VectorLoad::Zero64, .name = "zero64", .bytes = 8 },
    { .load = VectorLoad::Extend8x8S, .name = "extend8x8_s", .bytes = 8 },
    { .load = VectorLoad::Extend8x8U, .name = "extend8x8_u", .bytes = 8 },
    { .load = VectorLoad::Extend16x4S, .name = "extend16x4_s", .bytes = 8 },
    { .load = VectorLoad::Extend16x4U, .name = "extend16x4_u", .bytes = 8 },
    { .load = VectorLoad::Extend32x2S, .name = "extend32x2_s", .bytes = 8 },
    { .load = VectorLoad::Extend32x2U, .name = "extend32x2_u", .bytes = 8 },
});

/// The bytes of a vector, and so the most a vector access moves or a lane's index and width reach.
inline constexpr auto VectorBytes = uint64_t { 16 };

/// What an allocateArray fills its new array with (P20b): its `array_source` immediate, one enumerator per
/// array.new form. Its own operands are its ArraySourceTable row's.
enum class ArraySource : uint8_t
{
    Default, ///< array.new_default: (length); every element its type's default.
    Fill,    ///< array.new: (length, value); every element the value.
    Fixed,   ///< array.new_fixed: (values...); its length their count.
    Data,    ///< array.new_data: (offset, length) of the data segment its `segment` immediate names.
    Element, ///< array.new_elem: (offset, length) of the element segment its `segment` immediate names.
};

/// The last ArraySource enumerator, for checking ArraySourceTable's size.
inline constexpr auto LastArraySource = ArraySource::Element;

/// What a bulkArray does (P20b): its `bulk` immediate, one enumerator per bulk array instruction. Its
/// operands are its BulkArrayTable row's.
enum class BulkArrayKind : uint8_t
{
    Fill,        ///< array.fill: (array, offset, value, count).
    Copy,        ///< array.copy: (destination, destination offset, source, source offset, count).
    InitData,    ///< array.init_data: (array, offset, segment offset, count) of its `source` data segment.
    InitElement, ///< array.init_elem: (array, offset, segment offset, count) of its `source` element segment.
};

/// The last BulkArrayKind enumerator, for checking BulkArrayTable's size.
inline constexpr auto LastBulkArrayKind = BulkArrayKind::InitElement;

/// How many operands an instruction of a form takes: a fixed count, or any number.
enum class OperandArity : uint8_t
{
    Fixed, ///< Exactly the row's count.
    Any,   ///< Any number: array.new_fixed's values.
};

/// One ArraySource: its name in the Printer's text, and its allocateArray's own operands.
struct ArraySourceRow
{
    ArraySource source;    ///< The source; equal to the row's index.
    std::string_view name; ///< Its instruction's text.
    OperandArity arity;    ///< Whether its operands are a fixed count.
    uint8_t operands;      ///< Their count, for OperandArity::Fixed.
};

/// Every ArraySource, in enumerator order.
inline constexpr auto ArraySourceTable = std::to_array<ArraySourceRow>({
    { .source = ArraySource::Default,
      .name = "array.new_default",
      .arity = OperandArity::Fixed,
      .operands = 1 },
    { .source = ArraySource::Fill, .name = "array.new", .arity = OperandArity::Fixed, .operands = 2 },
    { .source = ArraySource::Fixed, .name = "array.new_fixed", .arity = OperandArity::Any, .operands = 0 },
    { .source = ArraySource::Data, .name = "array.new_data", .arity = OperandArity::Fixed, .operands = 2 },
    { .source = ArraySource::Element, .name = "array.new_elem", .arity = OperandArity::Fixed, .operands = 2 },
});

/// One BulkArrayKind: its instruction's text, and its bulkArray's operands.
struct BulkArrayRow
{
    BulkArrayKind kind;    ///< The kind; equal to the row's index.
    std::string_view name; ///< Its instruction's text.
    uint8_t operands;      ///< Its operands' count.
};

/// Every BulkArrayKind, in enumerator order.
inline constexpr auto BulkArrayTable = std::to_array<BulkArrayRow>({
    { .kind = BulkArrayKind::Fill, .name = "array.fill", .operands = 4 },
    { .kind = BulkArrayKind::Copy, .name = "array.copy", .operands = 5 },
    { .kind = BulkArrayKind::InitData, .name = "array.init_data", .operands = 4 },
    { .kind = BulkArrayKind::InitElement, .name = "array.init_elem", .operands = 4 },
});

/// What values an immediate field may hold.
enum class ImmediateValues : uint8_t
{
    UpTo,       ///< 0 to the row's maximum.
    PowerOfTwo, ///< A power of two up to the row's maximum: an access size.
};

/// One field of an instruction's immediates.
enum class ImmediateField : uint8_t
{
    Value,     ///< A constant's bits, zero-extended.
    Heap,      ///< A binary::AbstractHeapType: ref.null's heap.
    Function,  ///< A function index of the module.
    Memory,    ///< A memory index.
    Table,     ///< A table index.
    Global,    ///< A global index.
    TypeIndex, ///< A type index of the module: call_indirect's expected type.
    Offset,    ///< A byte offset added to an address.
    Size,      ///< An access's width in bytes: 1, 2, 4, 8, or a vector's 16; a lane's width.
    /// The bytes a check covers past its address: its access's width, or the span bounds-check elimination
    /// widened it to over the checks of its window (up to MaximumCheckSpan).
    Span,
    Extension,       ///< An Extension.
    Type,            ///< A Type: a FromImmediate result's.
    Trap,            ///< A runtime::TrapCode.
    Site,            ///< A runtime::PollSite.
    FrameCost,       ///< A frame's stack values (validate::ValidatedModule::frameCost).
    Stub,            ///< A runtime stub (the execution layer's RuntimeStubTable row).
    Field,           ///< A ContextValue: what loadContext and storeContext name.
    WordOffset,      ///< The byte offset of a table slot's word (runtime::RefSlotLayout::wordOffset).
    RowOffset,       ///< The byte offset of its dispatch row (runtime::RefSlotLayout::rowOffset).
    Target,          ///< A branch target's BlockId; an ArgumentCount always follows it.
    ArgumentCount,   ///< How many arguments the target before it takes.
    AtomicOperation, ///< A binary::AtomicOperation: an atomic read-modify-write's.
    Lane,            ///< A vector's lane, counted in lanes of the instruction's `size`: below 16 / size.
    ShuffleLane,     ///< One of i8x16.shuffle's lane indices: a byte of its two operands, below 32.
    VectorLoad,      ///< A VectorLoad: what a loadVector does with the bytes it reads.
    Lanes,           ///< A vector's float lane type, F32 or F64: what canonicalizeNanVector names.
    Tag,             ///< A tag index of the module: what a throw throws (P5b Decision D15).
    /// How many of a safepoint's operands are its exception roots (P5b Decision D16): the root set's exnrefs,
    /// dead ones included, which follow its own operands.
    Roots,
    /// The items of a safepoint's root set that are no exnref (a number, a constant null): visited by the
    /// sweep without being read (StackMapEntry::opaqueCount).
    OpaqueCount,
    LabelDepth, ///< The block, loop, if and try_table labels open at a safepoint (ExceptionSite::labelDepth).
    /// The innermost try_table around a safepoint, by its index among its function's handler records;
    /// NoHandler for none (ExceptionSite::innermostHandler).
    Handler,
    Cell,     ///< Which ExecutionState::hostScratch cell a caught value is read from (caughtValue).
    Nullness, ///< A Nullness: what is known of checkFunctionReference's reference.
    /// A binary::AbstractHeapType a cast tests against (P20b, D11): an abstract heap, or Concrete for the
    /// type its `type_index` immediate names.
    CastHeap,
    Nullable,    ///< A binary::Nullable: whether a cast admits a null.
    ArraySource, ///< An ArraySource: what an allocateArray fills its array with.
    Segment,     ///< A data or element segment index; 0 where the source names none.
    BulkArray,   ///< A BulkArrayKind: what a bulkArray does.
    /// What a bulkArray reads from: array.copy's source array type index, array.init_data's data segment or
    /// array.init_elem's element segment; 0 for array.fill.
    Source,
    /// The bytes an object takes in the GC heap (D3): what reserveObject reserves, at most
    /// runtime::InlineAllocationWindowBytes.
    Bytes,
    ContextSlot, ///< A component thread's context slot, below runtime::ContextSlotCount.
};

/// The last ImmediateField enumerator, for checking ImmediateFieldTable's size.
inline constexpr auto LastImmediateField = ImmediateField::ContextSlot;

/// One immediate field: its name in the Printer's text, and the values it may hold.
struct ImmediateFieldRow
{
    ImmediateField field;   ///< The field; equal to the row's index.
    std::string_view name;  ///< How the Printer names it.
    ImmediateValues values; ///< Which values up to maximum are allowed.
    uint64_t maximum;       ///< The largest value allowed.
};

namespace detail
{
    /// The largest value of a 32-bit index.
    inline constexpr auto IndexMaximum = uint64_t { std::numeric_limits<uint32_t>::max() };
} // namespace detail

/// The most bytes one check covers past its address (ImmediateField::Span): what bounds-check elimination
/// widens a check to at most, past every access's own width. A bound on the displacements its accesses then
/// take, well within a 32-bit displacement and every memory's guard arithmetic.
inline constexpr auto MaximumCheckSpan = uint64_t { 4'096 };

/// Every immediate field, in ImmediateField order: its name in the Printer's text, and the values it may
/// hold (ImmediateValues), each checked by the verifier.
inline constexpr auto ImmediateFieldTable = std::to_array<ImmediateFieldRow>({
    { .field = ImmediateField::Value,
      .name = "value",
      .values = ImmediateValues::UpTo,
      .maximum = std::numeric_limits<uint64_t>::max() },
    { .field = ImmediateField::Heap,
      .name = "heap",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(binary::AbstractHeapType::None) },
    { .field = ImmediateField::Function,
      .name = "function",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Memory,
      .name = "memory",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Table,
      .name = "table",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Global,
      .name = "global",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::TypeIndex,
      .name = "type_index",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Offset,
      .name = "offset",
      .values = ImmediateValues::UpTo,
      .maximum = std::numeric_limits<uint64_t>::max() },
    { .field = ImmediateField::Size,
      .name = "size",
      .values = ImmediateValues::PowerOfTwo,
      .maximum = VectorBytes },
    { .field = ImmediateField::Span,
      .name = "span",
      .values = ImmediateValues::UpTo,
      .maximum = MaximumCheckSpan },
    { .field = ImmediateField::Extension,
      .name = "extension",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(LastExtension) },
    { .field = ImmediateField::Type,
      .name = "type",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(LastType) },
    { .field = ImmediateField::Trap,
      .name = "trap",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(runtime::LastTrapCode) },
    { .field = ImmediateField::Site,
      .name = "site",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(runtime::LastPollSite) },
    { .field = ImmediateField::FrameCost,
      .name = "frame_cost",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Stub,
      .name = "stub",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Field,
      .name = "field",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(LastContextValue) },
    { .field = ImmediateField::WordOffset,
      .name = "word_offset",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::RowOffset,
      .name = "row_offset",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Target,
      .name = "target",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::ArgumentCount,
      .name = "arguments",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::AtomicOperation,
      .name = "operation",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(binary::LastAtomicOperation) },
    { .field = ImmediateField::Lane,
      .name = "lane",
      .values = ImmediateValues::UpTo,
      .maximum = VectorBytes - 1 },
    { .field = ImmediateField::ShuffleLane,
      .name = "shuffle_lane",
      .values = ImmediateValues::UpTo,
      .maximum = (2 * VectorBytes) - 1 },
    { .field = ImmediateField::VectorLoad,
      .name = "vector_load",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(LastVectorLoad) },
    { .field = ImmediateField::Lanes,
      .name = "lanes",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(LastType) },
    { .field = ImmediateField::Tag,
      .name = "tag",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Roots,
      .name = "roots",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::OpaqueCount,
      .name = "opaque",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::LabelDepth,
      .name = "label_depth",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Handler,
      .name = "handler",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Cell,
      .name = "cell",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Nullness,
      .name = "nullness",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(LastNullness) },
    { .field = ImmediateField::CastHeap,
      .name = "cast_heap",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(binary::LastAbstractHeapType) },
    { .field = ImmediateField::Nullable,
      .name = "nullable",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(binary::Nullable::Yes) },
    { .field = ImmediateField::ArraySource,
      .name = "array_source",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(LastArraySource) },
    { .field = ImmediateField::Segment,
      .name = "segment",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::BulkArray,
      .name = "bulk",
      .values = ImmediateValues::UpTo,
      .maximum = std::to_underlying(LastBulkArrayKind) },
    { .field = ImmediateField::Source,
      .name = "source",
      .values = ImmediateValues::UpTo,
      .maximum = detail::IndexMaximum },
    { .field = ImmediateField::Bytes,
      .name = "bytes",
      .values = ImmediateValues::UpTo,
      .maximum = runtime::InlineAllocationWindowBytes },
    { .field = ImmediateField::ContextSlot,
      .name = "slot",
      .values = ImmediateValues::UpTo,
      .maximum = runtime::ContextSlotCount - 1 },
});

/// The immediate layouts of Operations.def's ImmediateSchema column: the rows of ImmediateSchemaTable.
enum class ImmediateSchema : uint8_t
{
    None,     ///< No immediates.
    Value,    ///< {value}: a constant.
    Heap,     ///< {heap}: ref.null.
    Function, ///< {function}: ref.func, call, call_import.
    Memory,   ///< {memory}: memoryBase, memoryBound.
    /// {memory, offset, span}: checkMemory, checkMemoryIndex, clampAddress, unguardedAddress,
    /// inBoundsAddress.
    MemoryAccess,
    Load,        ///< {memory, size, extension, type}: load, whose result is a numeric type.
    StoreAccess, ///< {memory, size}: store, of its value's width or narrower.
    Offset,      ///< {offset}: guardAddress.
    TableCheck,  ///< {table, trap}: checkTable.
    Table,       ///< {table}: tableSize.
    /// {table, word_offset, row_offset}: loadTableElement and storeTableElement, which read a table slot's
    /// word at the first offset, and write it there and its dispatch row at the second.
    TableElement,
    /// {table, row_offset, trap}: loadTableRow, which reads a table slot's dispatch row at the offset and
    /// traps with the code where it is null.
    TableRow,
    TypeIndex,    ///< {type_index}: typeId.
    GlobalType,   ///< {global, type}: loadGlobal, whose result is a numeric type or Ref.
    Global,       ///< {global}: storeGlobal.
    ContextType,  ///< {field, type}: loadContext, whose result is its ContextValue's type.
    Context,      ///< {field}: storeContext, of a ContextValue generated code may write.
    PollSite,     ///< {site}: poll.
    FrameCost,    ///< {frame_cost}: enterFrame, leaveFrame.
    CallIndirect, ///< {type_index, table}: callIndirect.
    Stub,         ///< {stub}: callStub.
    Trap,         ///< {trap}: trapIf, trap.
    Jump,         ///< One target: jump.
    Branch,       ///< Two targets, taken when the condition is non-zero and when it is zero: branch.
    Switch,       ///< The fallback target, then any number of targets: switch.
    /// {memory, size, operation, type}: atomicReadModifyWrite, whose result and operand are an integer type.
    AtomicReadModifyWrite,
    AtomicCompareExchange, ///< {memory, size, type}: atomicCompareExchange, of an integer type.
    Vector,                ///< {value, value}: v128.const, its low 64 bits first.
    Shuffle,               ///< Sixteen {shuffle_lane}: i8x16.shuffle, the result's lowest byte's first.
    /// {lane, size, extension, type}: extractLane, whose result is the lane's scalar type, a narrow lane
    /// extended to an I32.
    ExtractLane,
    ReplaceLane, ///< {lane, size}: replaceLane, of its scalar operand's width or narrower.
    LoadVector,  ///< {memory, size, vector_load}: loadVector, of its VectorLoad's width.
    LaneAccess,  ///< {memory, size, lane}: loadLane and storeLane, of a lane's width.
    LaneType,    ///< {lanes}: canonicalizeNanVector, of a float lane type.
    /// {roots, opaque, label_depth, handler}, then the exception edges: one target per catch clause the site
    /// may unwind to in its own function, in unwind order (P5b Decisions D15 and D16). throwReference's, and
    /// what a call of SafepointCallTable appends to its own immediates where it is a safepoint.
    SafepointSite,
    ThrowSite,              ///< {tag}, then SafepointSite's fields and exception edges: throw.
    CaughtValue,            ///< {cell, type}: caughtValue.
    FunctionReferenceCheck, ///< {trap, nullness}: checkFunctionReference.
    /// {offset, size, extension, type}: loadField, whose result is a WebAssembly value of its field's width,
    /// a packed field's extended to an I32 (P20b).
    FieldLoad,
    FieldStore,      ///< {offset, size}: storeField, of its value's width or narrower (a packed field's).
    ArrayIndexCheck, ///< {size, trap}: checkArrayIndex, of its element's width.
    /// {type_index, array_source, segment}: allocateArray, then SafepointSite's fields (an allocation is
    /// always a safepoint, D5).
    ArrayAllocation,
    Cast,      ///< {cast_heap, type_index, nullable}: testCast.
    BulkArray, ///< {bulk, type_index, source}: bulkArray.
    Extension, ///< {extension}: i31.get.
    /// {type_index, bytes}: reserveObject, of an object of the type that takes the bytes (P20b).
    Reservation,
    ContextSlot, ///< {slot}: contextSlotGet32 to contextSlotSet64.
};

/// The last ImmediateSchema enumerator, for checking ImmediateSchemaTable's size.
inline constexpr auto LastImmediateSchema = ImmediateSchema::ContextSlot;

/// Which type a memory access's `size` immediate is checked against: an access is at most as wide as its
/// type, a float access is as wide as its type, and only a narrower load extends with a sign.
enum class AccessWidth : uint8_t
{
    None,         ///< The layout has no access width to check.
    OfType,       ///< The type its `type` immediate names: a load's result.
    OfValue,      ///< Its second operand's type: a store's value, a replaced lane's scalar.
    OfVectorLoad, ///< Its `vector_load` immediate's bytes (VectorLoadTable), exactly.
    OfLane,       ///< A lane's width: at most 8 bytes, its `lane` within the vector.
    /// The type its `type` immediate names, any WebAssembly value's: a field's load (P20b), exactly as wide
    /// as its type but for a packed field's I32.
    OfFieldType,
    OfFieldValue, ///< Its third operand's type: a field's store, as OfFieldType.
};

/// One immediate layout: its fixed fields, then a group of fields repeated any number of times, and
/// what its fields must agree on with the instruction's types.
struct ImmediateSchemaRow
{
    ImmediateSchema schema;                   ///< The layout; equal to the row's index.
    std::span<ImmediateField const> fixed;    ///< The fields every instruction of it has, in order.
    std::span<ImmediateField const> repeated; ///< The group that follows them zero or more times.
    /// The types its `type` immediate may name; every type when it has none. A `field` immediate narrows
    /// it further, to its ContextValue's type.
    TypeMask types = AnyType;
    AccessWidth width = AccessWidth::None; ///< Which type its `size` immediate must fit.
};

namespace detail
{
    using enum ImmediateField;
    inline constexpr auto NoFields = std::array<ImmediateField, 0> {};
    inline constexpr auto ValueFields = std::to_array({ Value });
    inline constexpr auto HeapFields = std::to_array({ Heap });
    inline constexpr auto FunctionFields = std::to_array({ Function });
    inline constexpr auto MemoryFields = std::to_array({ Memory });
    inline constexpr auto MemoryAccessFields = std::to_array({ Memory, Offset, Span });
    inline constexpr auto LoadFields = std::to_array({ Memory, Size, Extension, Type });
    inline constexpr auto StoreFields = std::to_array({ Memory, Size });
    inline constexpr auto AtomicReadModifyWriteFields =
        std::to_array({ Memory, Size, AtomicOperation, Type });
    inline constexpr auto AtomicCompareExchangeFields = std::to_array({ Memory, Size, Type });
    inline constexpr auto OffsetFields = std::to_array({ Offset });
    inline constexpr auto TableCheckFields = std::to_array({ Table, Trap });
    inline constexpr auto TableFields = std::to_array({ Table });
    inline constexpr auto TableElementFields = std::to_array({ Table, WordOffset, RowOffset });
    inline constexpr auto TableRowFields = std::to_array({ Table, RowOffset, Trap });
    inline constexpr auto TypeIndexFields = std::to_array({ TypeIndex });
    inline constexpr auto GlobalTypeFields = std::to_array({ Global, Type });
    inline constexpr auto GlobalFields = std::to_array({ Global });
    inline constexpr auto ContextTypeFields = std::to_array({ Field, Type });
    inline constexpr auto ContextFields = std::to_array({ Field });
    inline constexpr auto PollSiteFields = std::to_array({ Site });
    inline constexpr auto FrameCostFields = std::to_array({ FrameCost });
    inline constexpr auto CallIndirectFields = std::to_array({ TypeIndex, Table });
    inline constexpr auto StubFields = std::to_array({ Stub });
    inline constexpr auto TrapFields = std::to_array({ Trap });
    inline constexpr auto TargetFields = std::to_array({ Target, ArgumentCount });
    inline constexpr auto TwoTargetFields = std::to_array({ Target, ArgumentCount, Target, ArgumentCount });
    inline constexpr auto VectorFields = std::to_array({ Value, Value });
    inline constexpr auto ShuffleFields = std::to_array({ ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane,
                                                          ShuffleLane });
    inline constexpr auto ExtractLaneFields = std::to_array({ Lane, Size, Extension, Type });
    inline constexpr auto ReplaceLaneFields = std::to_array({ Lane, Size });
    inline constexpr auto LoadVectorFields = std::to_array({ Memory, Size, VectorLoad });
    inline constexpr auto LaneAccessFields = std::to_array({ Memory, Size, Lane });
    inline constexpr auto LaneTypeFields = std::to_array({ Lanes });
    inline constexpr auto SafepointSiteFields = std::to_array({ Roots, OpaqueCount, LabelDepth, Handler });
    inline constexpr auto ThrowSiteFields = std::to_array({ Tag, Roots, OpaqueCount, LabelDepth, Handler });
    /// The exception edges: one (block, argumentCount) per catch clause, whose arguments are the locals at
    /// the site (P5b Decision D15).
    inline constexpr auto ExceptionEdgeFields = TargetFields;
    inline constexpr auto CaughtValueFields = std::to_array({ Cell, Type });
    inline constexpr auto FunctionReferenceCheckFields = std::to_array({ Trap, Nullness });
    inline constexpr auto FieldLoadFields = std::to_array({ Offset, Size, Extension, Type });
    inline constexpr auto FieldStoreFields = std::to_array({ Offset, Size });
    inline constexpr auto ArrayIndexCheckFields = std::to_array({ Size, Trap });
    inline constexpr auto ArrayAllocationFields = std::to_array({ TypeIndex, ArraySource, Segment });
    inline constexpr auto CastFields = std::to_array({ CastHeap, TypeIndex, Nullable });
    inline constexpr auto BulkArrayFields = std::to_array({ BulkArray, TypeIndex, Source });
    inline constexpr auto ExtensionFields = std::to_array({ Extension });
    inline constexpr auto ReservationFields = std::to_array({ TypeIndex, Bytes });
    inline constexpr auto ContextSlotFields = std::to_array({ ContextSlot });
} // namespace detail

/// Every immediate layout, in ImmediateSchema order.
inline constexpr auto ImmediateSchemaTable = std::to_array<ImmediateSchemaRow>({
    { .schema = ImmediateSchema::None, .fixed = detail::NoFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Value, .fixed = detail::ValueFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Heap, .fixed = detail::HeapFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Function, .fixed = detail::FunctionFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Memory, .fixed = detail::MemoryFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::MemoryAccess,
      .fixed = detail::MemoryAccessFields,
      .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Load,
      .fixed = detail::LoadFields,
      .repeated = detail::NoFields,
      .types = NumberTypes,
      .width = AccessWidth::OfType },
    { .schema = ImmediateSchema::StoreAccess,
      .fixed = detail::StoreFields,
      .repeated = detail::NoFields,
      .width = AccessWidth::OfValue },
    { .schema = ImmediateSchema::Offset, .fixed = detail::OffsetFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::TableCheck,
      .fixed = detail::TableCheckFields,
      .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Table, .fixed = detail::TableFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::TableElement,
      .fixed = detail::TableElementFields,
      .repeated = detail::NoFields },
    { .schema = ImmediateSchema::TableRow, .fixed = detail::TableRowFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::TypeIndex, .fixed = detail::TypeIndexFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::GlobalType,
      .fixed = detail::GlobalTypeFields,
      .repeated = detail::NoFields,
      .types = WasmTypes },
    { .schema = ImmediateSchema::Global, .fixed = detail::GlobalFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::ContextType,
      .fixed = detail::ContextTypeFields,
      .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Context, .fixed = detail::ContextFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::PollSite, .fixed = detail::PollSiteFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::FrameCost, .fixed = detail::FrameCostFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::CallIndirect,
      .fixed = detail::CallIndirectFields,
      .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Stub, .fixed = detail::StubFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Trap, .fixed = detail::TrapFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Jump, .fixed = detail::TargetFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Branch, .fixed = detail::TwoTargetFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Switch, .fixed = detail::TargetFields, .repeated = detail::TargetFields },
    { .schema = ImmediateSchema::AtomicReadModifyWrite,
      .fixed = detail::AtomicReadModifyWriteFields,
      .repeated = detail::NoFields,
      .types = IndexTypes,
      .width = AccessWidth::OfType },
    { .schema = ImmediateSchema::AtomicCompareExchange,
      .fixed = detail::AtomicCompareExchangeFields,
      .repeated = detail::NoFields,
      .types = IndexTypes,
      .width = AccessWidth::OfType },
    { .schema = ImmediateSchema::Vector, .fixed = detail::VectorFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Shuffle, .fixed = detail::ShuffleFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::ExtractLane,
      .fixed = detail::ExtractLaneFields,
      .repeated = detail::NoFields,
      .types = LaneTypes,
      .width = AccessWidth::OfType },
    { .schema = ImmediateSchema::ReplaceLane,
      .fixed = detail::ReplaceLaneFields,
      .repeated = detail::NoFields,
      .width = AccessWidth::OfValue },
    { .schema = ImmediateSchema::LoadVector,
      .fixed = detail::LoadVectorFields,
      .repeated = detail::NoFields,
      .width = AccessWidth::OfVectorLoad },
    { .schema = ImmediateSchema::LaneAccess,
      .fixed = detail::LaneAccessFields,
      .repeated = detail::NoFields,
      .width = AccessWidth::OfLane },
    { .schema = ImmediateSchema::LaneType, .fixed = detail::LaneTypeFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::SafepointSite,
      .fixed = detail::SafepointSiteFields,
      .repeated = detail::ExceptionEdgeFields },
    { .schema = ImmediateSchema::ThrowSite,
      .fixed = detail::ThrowSiteFields,
      .repeated = detail::ExceptionEdgeFields },
    { .schema = ImmediateSchema::CaughtValue,
      .fixed = detail::CaughtValueFields,
      .repeated = detail::NoFields,
      .types = WasmTypes },
    { .schema = ImmediateSchema::FunctionReferenceCheck,
      .fixed = detail::FunctionReferenceCheckFields,
      .repeated = detail::NoFields },
    { .schema = ImmediateSchema::FieldLoad,
      .fixed = detail::FieldLoadFields,
      .repeated = detail::NoFields,
      .types = WasmTypes,
      .width = AccessWidth::OfFieldType },
    { .schema = ImmediateSchema::FieldStore,
      .fixed = detail::FieldStoreFields,
      .repeated = detail::NoFields,
      .width = AccessWidth::OfFieldValue },
    { .schema = ImmediateSchema::ArrayIndexCheck,
      .fixed = detail::ArrayIndexCheckFields,
      .repeated = detail::NoFields },
    { .schema = ImmediateSchema::ArrayAllocation,
      .fixed = detail::ArrayAllocationFields,
      .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Cast, .fixed = detail::CastFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::BulkArray, .fixed = detail::BulkArrayFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Extension, .fixed = detail::ExtensionFields, .repeated = detail::NoFields },
    { .schema = ImmediateSchema::Reservation,
      .fixed = detail::ReservationFields,
      .repeated = detail::NoFields },
    { .schema = ImmediateSchema::ContextSlot,
      .fixed = detail::ContextSlotFields,
      .repeated = detail::NoFields },
});

/// Every operation of the intermediate representation, generated from Operations.def. Two bytes: P5b's
/// vector rows (SimdOperations.def and Operations.def's own) took it past 256.
enum class Operation : uint16_t
{
#define ISOLINE_OPERATION(name, text, operands, result, effect, immediates) name,
#include <isoline/compiler/intermediate/Operations.def>
#undef ISOLINE_OPERATION
};

/// One operation: its text, its operands, results, effect and immediates.
struct OperationRow
{
    Operation operation;        ///< The operation; equal to the row's index.
    std::string_view text;      ///< Its name in the Printer's text.
    OperandSignature operands;  ///< Its operands.
    ResultRule result;          ///< Its results.
    Effect effect;              ///< What it does besides computing them.
    ImmediateSchema immediates; ///< Its immediates.
};

/// Every operation, in Operation order, generated from Operations.def.
inline constexpr auto OperationTable = std::to_array<OperationRow>({
#define ISOLINE_OPERATION(name, text, operands, result, effect, immediates) \
    { Operation::name,    text,           OperandSignature::operands,       \
      ResultRule::result, Effect::effect, ImmediateSchema::immediates },
#include <isoline/compiler/intermediate/Operations.def>
#undef ISOLINE_OPERATION
});

/// How many operations there are.
inline constexpr auto OperationCount = OperationTable.size();

/// The last Operation enumerator, as OperationTable counts them. C++23 cannot tell it from the enum's last
/// enumerator, as both come from Operations.def; a reflection check compares the two.
inline constexpr auto LastOperation = static_cast<Operation>(OperationCount - 1);

namespace detail
{
    /// Whether every row of @p table names, through @p key, the enumerator of its own index.
    template <typename Table, typename Key>
    [[nodiscard]] constexpr bool isInEnumeratorOrder(Table const& table, Key key) noexcept
    {
        auto index = std::size_t { 0 };
        for (auto const& row: table)
            if (static_cast<std::size_t>(key(row)) != index++)
                return false;
        return true;
    }
} // namespace detail

static_assert(TypeTable.size() == std::to_underlying(LastType) + 1
                  && detail::isInEnumeratorOrder(TypeTable, [](TypeRow const& row) { return row.type; }),
              "TypeTable must hold one row per Type, at the index of its enumerator");
static_assert(VectorLoadTable.size() == std::to_underlying(LastVectorLoad) + 1
                  && detail::isInEnumeratorOrder(VectorLoadTable,
                                                 [](VectorLoadRow const& row) { return row.load; }),
              "VectorLoadTable must hold one row per VectorLoad, at the index of its enumerator");
static_assert(ContextValueTable.size() == std::to_underlying(LastContextValue) + 1
                  && detail::isInEnumeratorOrder(ContextValueTable,
                                                 [](ContextValueRow const& row) { return row.value; }),
              "ContextValueTable must hold one row per ContextValue, at the index of its enumerator");
static_assert(OperandSignatureTable.size() == std::to_underlying(LastOperandSignature) + 1
                  && detail::isInEnumeratorOrder(OperandSignatureTable,
                                                 [](OperandSignatureRow const& row) {
                                                     return row.signature;
                                                 }),
              "OperandSignatureTable must hold one row per OperandSignature, at the index of its enumerator");
static_assert(ImmediateFieldTable.size() == std::to_underlying(LastImmediateField) + 1
                  && detail::isInEnumeratorOrder(ImmediateFieldTable,
                                                 [](ImmediateFieldRow const& row) { return row.field; }),
              "ImmediateFieldTable must hold one row per ImmediateField, at the index of its enumerator");
static_assert(ImmediateSchemaTable.size() == std::to_underlying(LastImmediateSchema) + 1
                  && detail::isInEnumeratorOrder(ImmediateSchemaTable,
                                                 [](ImmediateSchemaRow const& row) { return row.schema; }),
              "ImmediateSchemaTable must hold one row per ImmediateSchema, at the index of its enumerator");
static_assert(ArraySourceTable.size() == std::to_underlying(LastArraySource) + 1
                  && detail::isInEnumeratorOrder(ArraySourceTable,
                                                 [](ArraySourceRow const& row) { return row.source; }),
              "ArraySourceTable must hold one row per ArraySource, at the index of its enumerator");
static_assert(BulkArrayTable.size() == std::to_underlying(LastBulkArrayKind) + 1
                  && detail::isInEnumeratorOrder(BulkArrayTable,
                                                 [](BulkArrayRow const& row) { return row.kind; }),
              "BulkArrayTable must hold one row per BulkArrayKind, at the index of its enumerator");
static_assert(detail::isInEnumeratorOrder(OperationTable,
                                          [](OperationRow const& row) { return row.operation; }),
              "OperationTable must hold one row per Operation, at the index of its enumerator");
static_assert(Operation {} == Operation::Removed, "a value-initialized instruction is a removed one");

/// The row of @p operation.
/// @param operation An Operation enumerator.
/// @return Its row in OperationTable.
[[nodiscard]] constexpr OperationRow const& operationRow(Operation operation) noexcept
{
    return OperationTable[std::to_underlying(operation)];
}

/// Whether @p operation is one of Operations.def's rows, which a value cast from elsewhere need not be.
[[nodiscard]] constexpr bool isOperation(Operation operation) noexcept
{
    return std::to_underlying(operation) < OperationCount;
}

/// What @p operation does besides computing its results.
/// @param operation An Operation enumerator.
/// @return Its row's effect.
[[nodiscard]] constexpr Effect effectOf(Operation operation) noexcept
{
    return operationRow(operation).effect;
}

/// The name of @p operation in the Printer's text.
/// @param operation An Operation enumerator.
/// @return Its row's text.
[[nodiscard]] constexpr std::string_view nameOf(Operation operation) noexcept
{
    return operationRow(operation).text;
}

/// Whether @p operation ends a block.
/// @param operation An Operation enumerator.
/// @return Whether its effect is Control.
[[nodiscard]] constexpr bool isTerminator(Operation operation) noexcept
{
    return effectOf(operation) == Effect::Control;
}

/// The Type a single-result rule fixes.
/// @param rule A ResultRule.
/// @return It, for I32, I64, F32, F64, Ref, Pointer and V128; none for the rules that fix no type.
[[nodiscard]] constexpr std::optional<Type> fixedTypeOf(ResultRule rule) noexcept
{
    switch (rule)
    {
        case ResultRule::I32: return Type::I32;
        case ResultRule::I64: return Type::I64;
        case ResultRule::F32: return Type::F32;
        case ResultRule::F64: return Type::F64;
        case ResultRule::Ref: return Type::Ref;
        case ResultRule::Pointer: return Type::Pointer;
        case ResultRule::V128: return Type::V128;
        case ResultRule::None:
        case ResultRule::SameAsOperand0:
        case ResultRule::FromImmediate:
        case ResultRule::Multiple: return std::nullopt;
    }
    return std::nullopt; // uncovered(result-rule-without-case)
}

/// The row of @p type.
/// @param type A Type enumerator.
/// @return Its row in TypeTable.
[[nodiscard]] constexpr TypeRow const& typeRow(Type type) noexcept
{
    return TypeTable[std::to_underlying(type)];
}

/// Whether @p type is one of TypeTable's rows.
[[nodiscard]] constexpr bool isType(Type type) noexcept
{
    return std::to_underlying(type) <= std::to_underlying(LastType);
}

/// The row of @p load.
[[nodiscard]] constexpr VectorLoadRow const& vectorLoadRow(VectorLoad load) noexcept
{
    return VectorLoadTable[std::to_underlying(load)];
}

/// The row of @p value.
[[nodiscard]] constexpr ContextValueRow const& contextValueRow(ContextValue value) noexcept
{
    return ContextValueTable[std::to_underlying(value)];
}

/// The row of @p signature.
[[nodiscard]] constexpr OperandSignatureRow const& operandSignatureRow(OperandSignature signature) noexcept
{
    return OperandSignatureTable[std::to_underlying(signature)];
}

/// The row of @p schema.
[[nodiscard]] constexpr ImmediateSchemaRow const& immediateSchemaRow(ImmediateSchema schema) noexcept
{
    return ImmediateSchemaTable[std::to_underlying(schema)];
}

/// The row of @p field.
[[nodiscard]] constexpr ImmediateFieldRow const& immediateFieldRow(ImmediateField field) noexcept
{
    return ImmediateFieldTable[std::to_underlying(field)];
}

/// The field of the immediate at @p index of an instruction laid out as @p schema.
/// @param schema The layout.
/// @param index The immediate's index; past the fixed fields it must lie in a repeated group, which the
///              schema must have.
/// @return Its field.
[[nodiscard]] constexpr ImmediateField immediateFieldAt(ImmediateSchemaRow const& schema,
                                                        std::size_t index) noexcept
{
    if (index < schema.fixed.size())
        return schema.fixed[index];
    return schema.repeated[(index - schema.fixed.size()) % schema.repeated.size()];
}

/// Whether @p rows, a table of the operations an effect's rule does not cover, name each operation at most
/// once, in Operation's order: the row-order check of such an exception table.
/// @param rows The table.
/// @param operation Its rows' operation.
/// @return Whether they do.
template <typename Rows, typename Projection>
[[nodiscard]] consteval bool isInOperationOrder(Rows const& rows, Projection operation) noexcept
{
    return std::ranges::adjacent_find(rows, std::greater_equal<> {}, operation) == std::ranges::end(rows);
}

/// The operations that may carry a safepoint after their own immediates, in Operation order: each may append
/// ImmediateSchema::SafepointSite's fields and exception edges to its own immediates, and its exception
/// roots, then its edges' arguments, to its operands. The calls are safepoints where their module uses
/// exception handling (P5b Decision D16). A runtime stub's call is one only where its stub may suspend the
/// fiber (a wait under WaitPolicy::Suspend, translation::StubSuspension), so that another fiber's sweep reads
/// its roots meanwhile: it has no exception edges, as no stub runs guest code, so no exception unwinds
/// through one but a throw's. The allocations always are (P20b, D5: a collection may run at each,
/// AllocationTable), with no exception edges and no handler either, as an allocation unwinds nothing. throw
/// and throwReference are safepoints by their own schemas.
inline constexpr auto SafepointCallTable = std::to_array({
    Operation::Call,
    Operation::CallIndirect,
    Operation::CallReference,
    Operation::CallImport,
    Operation::CallStub,
    Operation::AllocateStruct,
    Operation::AllocateArray,
});

/// The allocations of the GC heap (P20b, D5), in Operation order: each is always a safepoint, carrying
/// SafepointSite's fields (the verifier refuses one without them, VerifierErrorCode::ImmediateCount).
inline constexpr auto AllocationTable = std::to_array({
    Operation::AllocateStruct,
    Operation::AllocateArray,
});

static_assert(isInOperationOrder(AllocationTable, std::identity {}),
              "AllocationTable must name each operation once, in Operation order");

/// Whether @p operation allocates in the GC heap, and so is always a safepoint (AllocationTable).
[[nodiscard]] constexpr bool isAllocation(Operation operation) noexcept
{
    return std::ranges::contains(AllocationTable, operation);
}

static_assert(
    isInOperationOrder(SafepointCallTable, std::identity {})
        && std::ranges::all_of(SafepointCallTable,
                               [](Operation operation) {
                                   auto const& schema =
                                       immediateSchemaRow(operationRow(operation).immediates);
                                   return effectOf(operation) == Effect::Call && schema.repeated.empty();
                               }),
    "SafepointCallTable must name calls without a repeated immediate group, each once, in Operation "
    "order: their safepoint's fields follow their own fixed ones");

/// Whether an instruction of @p operation may carry a safepoint after its own immediates
/// (SafepointCallTable).
[[nodiscard]] constexpr bool mayCarrySafepoint(Operation operation) noexcept
{
    return std::ranges::contains(SafepointCallTable, operation);
}

/// How one instruction's immediates are laid out: its row's schema, followed, for a call that is a safepoint,
/// by ImmediateSchema::SafepointSite's.
struct ImmediateLayout
{
    ImmediateSchemaRow const* own = nullptr;  ///< Its row's schema.
    ImmediateSchemaRow const* site = nullptr; ///< SafepointSite's, appended; null where it carries none.

    /// The fields every instruction of the layout has.
    [[nodiscard]] constexpr std::size_t fixedCount() const noexcept
    {
        return own->fixed.size() + (site != nullptr ? site->fixed.size() : 0);
    }

    /// The group repeated after the fixed fields; empty where there is none.
    [[nodiscard]] constexpr std::span<ImmediateField const> repeated() const noexcept
    {
        return site != nullptr ? site->repeated : own->repeated;
    }

    /// The field of the immediate at @p index.
    /// @param index The immediate's index; past the fixed fields it must lie in a repeated group, which the
    ///              layout must have.
    [[nodiscard]] constexpr ImmediateField fieldAt(std::size_t index) const noexcept
    {
        if (site == nullptr)
            return immediateFieldAt(*own, index);
        if (index < own->fixed.size())
            return own->fixed[index];
        return immediateFieldAt(*site, index - own->fixed.size());
    }

    /// Where its safepoint's fields begin (ImmediateField::Roots, then OpaqueCount, LabelDepth and Handler):
    /// none where it is no safepoint.
    [[nodiscard]] constexpr std::optional<std::size_t> safepointAt() const noexcept
    {
        if (site != nullptr)
            return own->fixed.size();
        auto const found = std::ranges::find(own->fixed, ImmediateField::Roots);
        if (found == own->fixed.end())
            return std::nullopt;
        return static_cast<std::size_t>(found - own->fixed.begin());
    }

    /// Whether any of its fields is a target.
    [[nodiscard]] constexpr bool hasTargets() const noexcept
    {
        auto const holds = [](std::span<ImmediateField const> fields) {
            return std::ranges::contains(fields, ImmediateField::Target);
        };
        return holds(own->fixed) || holds(own->repeated) || (site != nullptr && holds(site->repeated));
    }
};

/// The layout of an instruction of @p operation with @p count immediates: a call of SafepointCallTable with
/// more immediates than its own schema's fixed fields carries a safepoint.
/// @param operation An Operation enumerator.
/// @param count How many immediates the instruction has.
/// @return Its layout.
[[nodiscard]] constexpr ImmediateLayout immediateLayoutOf(Operation operation, std::size_t count) noexcept
{
    auto const& own = immediateSchemaRow(operationRow(operation).immediates);
    if (mayCarrySafepoint(operation) && count > own.fixed.size())
        return ImmediateLayout { .own = &own, .site = &immediateSchemaRow(ImmediateSchema::SafepointSite) };
    return ImmediateLayout { .own = &own };
}

} // namespace isoline::compiler::intermediate
