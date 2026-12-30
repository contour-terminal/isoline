// SPDX-License-Identifier: Apache-2.0
// The meanings of the atomic operations (#539, OperationMeaningsAtomic.def) and of the memory, table, global,
// reference and heap operations (#540, OperationMeaningsMemory.def), held to what the runtime does: the value
// each returns and the bytes each writes (#528's E7), on small memory images.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/GcSelection.hpp>
#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/interpreter/LittleEndian.hpp>
#include <isoline/runtime/AtomicKernels.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/GcHeapView.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/RefSlot.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheckTables.hpp>
#include <isoline/validate/Subtyping.hpp>

using isoline::binary::AtomicOperation;
using isoline::compiler::intermediate::Extension;
using isoline::compiler::intermediate::ImmediateField;
using isoline::compiler::intermediate::meaningOf;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationContext;
using isoline::compiler::intermediate::OperationMeaning;
using isoline::compiler::intermediate::operationTypeVariableOf;
using isoline::compiler::intermediate::operationVariableOf;
using isoline::compiler::intermediate::Type;
using isoline::compiler::machine::applyEffects;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::evaluate;
using isoline::compiler::machine::MemoryOrder;

namespace
{

/// Enough variables for every operand, immediate, type and context an operation's meaning names.
using Variables = std::array<BitVector, 64>;

/// The 64-bit value @p bits as a variable.
constexpr BitVector word(uint64_t bits)
{
    return BitVector { .low = bits, .width = 64 };
}

/// A memory image: 64 bytes, 16-byte aligned, so that an access at an aligned address is aligned on the host.
struct alignas(16) Image
{
    std::array<uint8_t, 64> bytes {};
};

/// Writes the low @p count bytes of @p value, at most 8, at the start of @p bytes, little-endian on every
/// host: as linear memory is, and as a meaning's loads and writes have the runtime's records, whose fields
/// compiled code accesses on little-endian hosts alone.
void putLittleEndian(std::span<uint8_t> bytes, uint64_t value, std::size_t count)
{
    auto encoded = std::array<std::byte, sizeof(uint64_t)> {};
    isoline::interpreter::storeLittleEndian<uint64_t>(encoded, value);
    std::ranges::copy(std::span(encoded).first(count), std::as_writable_bytes(bytes.first(count)).begin());
}

/// The integer of the first @p count bytes of @p bytes, at most 8, as putLittleEndian() writes them.
uint64_t littleEndianOf(std::span<uint8_t const> bytes, std::size_t count)
{
    auto encoded = std::array<std::byte, sizeof(uint64_t)> {};
    std::ranges::copy(std::as_bytes(bytes.first(count)), encoded.begin());
    return isoline::interpreter::loadLittleEndian<uint64_t>(encoded);
}

/// The address the atomic cases access, within an Image.
constexpr auto AccessAddress = uint64_t { 16 };

/// What @p row returns on @p variables and @p image: its result at 128 bits.
BitVector resultOf(OperationMeaning const& row, Variables const& variables, Image const& image)
{
    return evaluate(row.nodes, *row.result, variables, image.bytes);
}

/// @p image after @p row's writes on @p variables.
Image writtenBy(OperationMeaning const& row, Variables const& variables, Image image)
{
    applyEffects(row.nodes, row.effects, variables, image.bytes);
    return image;
}

/// The edge values of an access of @p bytes bytes: 0, 1, all ones, the sign bit alone and every bit but it,
/// and a pattern, each wrapped to the width.
std::vector<uint64_t> edgesOf(unsigned bytes)
{
    auto const mask = bytes == 8 ? ~uint64_t { 0 } : (uint64_t { 1 } << (bytes * 8U)) - 1U;
    auto const sign = uint64_t { 1 } << ((bytes * 8U) - 1U);
    auto values = std::vector<uint64_t> { 0, 1, mask, sign, mask ^ sign, 0x0123'4567'89AB'CDEF & mask };
    return values;
}

/// What the runtime's atomic kernel (the interpreter's semantics, runtime::sharedAtomicKernel()) returns and
/// leaves in @p image for @p Operation of a T at AccessAddress.
template <AtomicOperation Operation, typename T>
uint64_t runtimeAccess(Image& image, uint64_t operand, uint64_t replacement)
{
    auto* const address = reinterpret_cast<std::byte*>(image.bytes.data() + AccessAddress);
    return isoline::runtime::sharedAtomicKernel<Operation, T>(
        address, static_cast<T>(operand), static_cast<T>(replacement));
}

/// runtimeAccess() of @p Operation at a width of @p bytes.
template <AtomicOperation Operation>
uint64_t runtimeAccessOf(unsigned bytes, Image& image, uint64_t operand, uint64_t replacement)
{
    switch (bytes)
    {
        case 1: return runtimeAccess<Operation, uint8_t>(image, operand, replacement);
        case 2: return runtimeAccess<Operation, uint16_t>(image, operand, replacement);
        case 4: return runtimeAccess<Operation, uint32_t>(image, operand, replacement);
        default: return runtimeAccess<Operation, uint64_t>(image, operand, replacement);
    }
}

/// runtimeAccess() of @p operation at a width of @p bytes.
uint64_t runtimeAccessOf(
    AtomicOperation operation, unsigned bytes, Image& image, uint64_t operand, uint64_t replacement)
{
    switch (operation)
    {
        case AtomicOperation::Load:
            return runtimeAccessOf<AtomicOperation::Load>(bytes, image, operand, replacement);
        case AtomicOperation::Store:
            return runtimeAccessOf<AtomicOperation::Store>(bytes, image, operand, replacement);
        case AtomicOperation::Add:
            return runtimeAccessOf<AtomicOperation::Add>(bytes, image, operand, replacement);
        case AtomicOperation::Sub:
            return runtimeAccessOf<AtomicOperation::Sub>(bytes, image, operand, replacement);
        case AtomicOperation::And:
            return runtimeAccessOf<AtomicOperation::And>(bytes, image, operand, replacement);
        case AtomicOperation::Or:
            return runtimeAccessOf<AtomicOperation::Or>(bytes, image, operand, replacement);
        case AtomicOperation::Xor:
            return runtimeAccessOf<AtomicOperation::Xor>(bytes, image, operand, replacement);
        case AtomicOperation::Exchange:
            return runtimeAccessOf<AtomicOperation::Exchange>(bytes, image, operand, replacement);
        case AtomicOperation::CompareExchange:
            return runtimeAccessOf<AtomicOperation::CompareExchange>(bytes, image, operand, replacement);
    }
    return 0;
}

/// The IR operation an atomic access of @p operation lowers to.
Operation operationOf(AtomicOperation operation)
{
    switch (operation)
    {
        case AtomicOperation::Load: return Operation::AtomicLoad;
        case AtomicOperation::Store: return Operation::AtomicStore;
        case AtomicOperation::CompareExchange: return Operation::AtomicCompareExchange;
        default: return Operation::AtomicReadModifyWrite;
    }
}

/// An image whose bytes at AccessAddress hold @p value, little-endian, and whose others a pattern, so that a
/// write past its width shows.
Image imageHolding(uint64_t value, unsigned bytes)
{
    auto image = Image {};
    for (auto const index: std::views::iota(std::size_t { 0 }, image.bytes.size()))
        image.bytes[index] = static_cast<uint8_t>(0xA5U ^ index);
    putLittleEndian(std::span(image.bytes).subspan(AccessAddress), value, bytes);
    return image;
}

} // namespace

TEST_CASE("OperationMeanings.atomicsAgreeWithNumerics")
{
    for (auto const& row: isoline::binary::AtomicOperationTable)
    {
        auto const operation = row.operation;
        auto const meaning = meaningOf(operationOf(operation));
        REQUIRE(meaning.has_value());
        CHECK(meaning->order == MemoryOrder::SequentiallyConsistent);
        CHECK_FALSE(meaning->trapsWhen.has_value());
        for (auto const bytes: { 1U, 2U, 4U, 8U })
        {
            auto const edges = edgesOf(bytes);
            for (auto const old: edges)
            {
                for (auto const operand: edges)
                {
                    // A compare-exchange expects the old value once, every other edge otherwise.
                    auto const replacement = 0xFEDC'BA98'7654'3210;
                    CAPTURE(isoline::binary::atomicOperationRow(operation).textStem, bytes, old, operand);
                    auto variables = Variables {};
                    variables[operationVariableOf(0)] = word(AccessAddress);
                    // The operands' registers hold junk above the width, which the access ignores.
                    variables[operationVariableOf(1)] =
                        word(operand | (bytes == 8 ? 0 : 0xDEAD'0000'0000'0000));
                    variables[operationVariableOf(2)] = word(replacement);
                    if (operation == AtomicOperation::Store)
                        variables[operationVariableOf(1)] = word(operand);
                    if (operation == AtomicOperation::CompareExchange)
                    {
                        variables[operationVariableOf(1)] = word(operand);
                        variables[operationVariableOf(2)] = word(replacement);
                    }
                    variables[operationVariableOf(ImmediateField::Size)] = word(bytes);
                    variables[operationVariableOf(ImmediateField::AtomicOperation)] =
                        word(std::to_underlying(operation));
                    variables[operationVariableOf(ImmediateField::Type)] =
                        word(std::to_underlying(bytes == 8 ? Type::I64 : Type::I32));
                    auto const before = imageHolding(old, bytes);
                    auto expected = before;
                    auto const returned = runtimeAccessOf(operation, bytes, expected, operand, replacement);
                    if (meaning->result.has_value())
                        CHECK(resultOf(*meaning, variables, before)
                              == BitVector { .low = returned, .width = 128 });
                    else
                        CHECK(operation == AtomicOperation::Store);
                    CHECK(writtenBy(*meaning, variables, before).bytes == expected.bytes);
                }
            }
        }
    }
}

TEST_CASE("OperationMeanings.everyAtomicOperationHasAMeaning")
{
    // Every operation of Effect::Atomic: the accesses, the fence and a shared memory's size. A wait and a
    // notify are stub calls (callStub), whose meanings are their contracts' (#541).
    for (auto const& row: isoline::compiler::intermediate::OperationTable)
    {
        if (row.effect != isoline::compiler::intermediate::Effect::Atomic)
            continue;
        CAPTURE(row.text);
        auto const meaning = meaningOf(row.operation);
        REQUIRE(meaning.has_value());
        CHECK(meaning->order == MemoryOrder::SequentiallyConsistent);
    }
    auto const fence = meaningOf(Operation::Fence);
    REQUIRE(fence.has_value());
    CHECK(fence->effects.empty());
    CHECK_FALSE(fence->result.has_value());
}

namespace
{

/// A memory image of the runtime's records (#540): 8 KiB, 16-byte aligned, every record at an offset of its
/// own so that a meaning's address arithmetic reaches it there, the others a pattern. Its fields are
/// little-endian on every host, as compiled code finds them: the runtime's own records are in the host's
/// order, so a case takes the values the runtime computes (wordOf(), encodeValue()'s words), never its bytes.
struct alignas(16) Records
{
    std::array<uint8_t, 8192> bytes {};

    Records()
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
            bytes[index] = static_cast<uint8_t>(0x5AU ^ index);
    }

    /// Writes the low @p count bytes of @p value at @p offset, little-endian.
    void put(std::size_t offset, uint64_t value, std::size_t count = 8)
    {
        putLittleEndian(std::span(bytes).subspan(offset), value, count);
    }

    /// The little-endian integer of the @p count bytes at @p offset.
    [[nodiscard]] uint64_t get(std::size_t offset, std::size_t count = 8) const
    {
        return littleEndianOf(std::span(bytes).subspan(offset), count);
    }
};

// Where each record lies in a Records image.
constexpr auto ContextAt = std::size_t { 0 };     ///< The instance context, its fields below TableOfAt.
constexpr auto TableOfAt = std::size_t { 2048 };  ///< A table of pointers the context names (memories, …).
constexpr auto RecordAt = std::size_t { 2304 };   ///< The record the table's entry 1 points at.
constexpr auto StateAt = std::size_t { 4096 };    ///< The execution state, its fields below HeapViewAt.
constexpr auto HeapViewAt = std::size_t { 6144 }; ///< The GC heap's view.

/// Variables naming ContextAt and StateAt as the instance context and execution state.
Variables contextVariables()
{
    auto variables = Variables {};
    variables[operationVariableOf(OperationContext::InstanceContext)] = word(ContextAt);
    variables[operationVariableOf(OperationContext::ExecutionState)] = word(StateAt);
    return variables;
}

/// What @p row computes on @p variables and @p records, at its result's width.
BitVector resultOn(OperationMeaning const& row, Variables const& variables, Records const& records)
{
    return evaluate(row.nodes, *row.result, variables, records.bytes);
}

/// @p records after @p row's writes on @p variables.
Records writtenOn(OperationMeaning const& row, Variables const& variables, Records records)
{
    applyEffects(row.nodes, row.effects, variables, records.bytes);
    return records;
}

/// The meaning of @p operation, which must have one.
OperationMeaning rowOf(Operation operation)
{
    auto const row = meaningOf(operation);
    REQUIRE(row.has_value());
    return *row;
}

/// A 32-bit value as a BitVector of @p width bits.
constexpr BitVector bitsOf(uint64_t value, uint8_t width)
{
    return BitVector { .low = value, .width = width };
}

} // namespace

TEST_CASE("OperationMeanings.memoryEffectsAgreeWithTheInterpreter")
{
    using isoline::compiler::InstanceContextField;
    using isoline::compiler::layoutOf;
    for (auto const& row: isoline::compiler::InstanceContextLayout)
        REQUIRE(row.offset + row.size <= TableOfAt - ContextAt);
    for (auto const& row: isoline::compiler::ExecutionStateLayout)
        REQUIRE(row.offset + row.size <= HeapViewAt - StateAt);

    SECTION("load and store: the bytes little-endian, extended as the plain kernels read them")
    {
        auto const load = rowOf(Operation::Load);
        auto const store = rowOf(Operation::Store);
        CHECK(load.order == MemoryOrder::Plain);
        CHECK(store.order == MemoryOrder::Plain);
        CHECK_FALSE(store.result.has_value());
        auto before = Image {};
        for (auto const index: std::views::iota(std::size_t { 0 }, before.bytes.size()))
            before.bytes[index] = static_cast<uint8_t>(0x80U + (index * 7U));
        struct Case
        {
            uint8_t bytes;
            Extension extension;
            Type type;
            uint64_t expected; ///< What the interpreter's load gives, at the type's width.
        };
        auto const* const at = reinterpret_cast<std::byte const*>(before.bytes.data() + AccessAddress);
        using isoline::runtime::plainLoad;
        auto const cases = std::to_array<Case>({
            { 1, Extension::Zero, Type::I32, plainLoad<uint8_t>(at) },
            { 1,
              Extension::Sign,
              Type::I32,
              static_cast<uint32_t>(static_cast<int8_t>(plainLoad<uint8_t>(at))) },
            { 1,
              Extension::Sign,
              Type::I64,
              static_cast<uint64_t>(static_cast<int8_t>(plainLoad<uint8_t>(at))) },
            { 2,
              Extension::Sign,
              Type::I32,
              static_cast<uint32_t>(static_cast<int16_t>(plainLoad<uint16_t>(at))) },
            { 2, Extension::Zero, Type::I64, plainLoad<uint16_t>(at) },
            { 4,
              Extension::Sign,
              Type::I64,
              static_cast<uint64_t>(static_cast<int32_t>(plainLoad<uint32_t>(at))) },
            { 4, Extension::Zero, Type::F32, plainLoad<uint32_t>(at) },
            { 8, Extension::Zero, Type::I64, plainLoad<uint64_t>(at) },
            { 8, Extension::Zero, Type::Ref, plainLoad<uint64_t>(at) },
        });
        for (auto const& each: cases)
        {
            CAPTURE(each.bytes, std::to_underlying(each.extension), std::to_underlying(each.type));
            auto variables = Variables {};
            variables[operationVariableOf(0)] = word(AccessAddress);
            variables[operationVariableOf(ImmediateField::Size)] = word(each.bytes);
            variables[operationVariableOf(ImmediateField::Extension)] =
                word(std::to_underlying(each.extension));
            variables[operationVariableOf(ImmediateField::Type)] = word(std::to_underlying(each.type));
            CHECK(resultOf(load, variables, before) == BitVector { .low = each.expected, .width = 128 });
        }
        // A v128's sixteen bytes.
        auto variables = Variables {};
        variables[operationVariableOf(0)] = word(AccessAddress);
        variables[operationVariableOf(ImmediateField::Size)] = word(16);
        variables[operationVariableOf(ImmediateField::Type)] = word(std::to_underlying(Type::V128));
        CHECK(resultOf(load, variables, before)
              == BitVector {
                  .low = plainLoad<uint64_t>(at), .high = plainLoad<uint64_t>(at + 8), .width = 128 });

        for (auto const bytes: { 1U, 2U, 4U, 8U, 16U })
        {
            CAPTURE(bytes);
            auto const value =
                BitVector { .low = 0x0123'4567'89AB'CDEF, .high = 0xFEDC'BA98'7654'3210, .width = 128 };
            variables[operationVariableOf(1)] = value;
            variables[operationVariableOf(ImmediateField::Size)] = word(bytes);
            auto expected = before;
            auto* const into = reinterpret_cast<std::byte*>(expected.bytes.data() + AccessAddress);
            switch (bytes)
            {
                case 1: isoline::runtime::plainStore<uint8_t>(into, static_cast<uint8_t>(value.low)); break;
                case 2: isoline::runtime::plainStore<uint16_t>(into, static_cast<uint16_t>(value.low)); break;
                case 4: isoline::runtime::plainStore<uint32_t>(into, static_cast<uint32_t>(value.low)); break;
                case 8: isoline::runtime::plainStore<uint64_t>(into, value.low); break;
                default:
                    isoline::runtime::plainStore<uint64_t>(into, value.low);
                    isoline::runtime::plainStore<uint64_t>(into + 8, value.high);
            }
            CHECK(writtenBy(store, variables, before).bytes == expected.bytes);
        }
    }

    SECTION("memory_base, memory_bound and table_size read the views the context names")
    {
        auto records = Records {};
        records.put(ContextAt + layoutOf(InstanceContextField::Memories).offset, TableOfAt);
        records.put(TableOfAt + 8, RecordAt);
        records.put(RecordAt + layoutOf(isoline::compiler::MemoryViewField::Base).offset, 0x7000'1234'5678);
        records.put(RecordAt + layoutOf(isoline::compiler::MemoryViewField::Bytes).offset, 0x2'0000);
        auto variables = contextVariables();
        variables[operationVariableOf(ImmediateField::Memory)] = word(1);
        CHECK(resultOn(rowOf(Operation::MemoryBase), variables, records) == word(0x7000'1234'5678));
        CHECK(resultOn(rowOf(Operation::MemoryBound), variables, records) == word(0x2'0000));
        CHECK(resultOn(rowOf(Operation::SharedMemorySize), variables, records) == word(0x2'0000));

        records.put(ContextAt + layoutOf(InstanceContextField::Tables).offset, TableOfAt);
        records.put(RecordAt + layoutOf(isoline::compiler::TableViewField::Size).offset, 77);
        records.put(StateAt, 0); // not read
        variables[operationVariableOf(ImmediateField::Table)] = word(1);
        CHECK(resultOn(rowOf(Operation::TableSize), variables, records) == word(77));
        records.put(ContextAt + layoutOf(InstanceContextField::Table0).offset, RecordAt + 16);
        records.put(RecordAt + 16 + layoutOf(isoline::compiler::TableViewField::Size).offset, 5);
        variables[operationVariableOf(ImmediateField::Table)] = word(0);
        CHECK(resultOn(rowOf(Operation::TableSize), variables, records) == word(5));
    }

    SECTION("table elements: the word, then the slot's dispatch row as the store computes it")
    {
        constexpr auto SlotAt = std::size_t { 7168 };
        auto const slotLayout = isoline::runtime::RefSlot::layout();
        auto records = Records {};
        records.put(StateAt + layoutOf(isoline::compiler::ExecutionStateField::DispatchRows).offset,
                    0x10'0000);
        auto variables = contextVariables();
        variables[operationVariableOf(0)] = word(SlotAt);
        variables[operationVariableOf(ImmediateField::WordOffset)] = word(slotLayout.wordOffset);
        variables[operationVariableOf(ImmediateField::RowOffset)] = word(slotLayout.rowOffset);
        auto const function = isoline::runtime::wordOf(
            isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Func,
                                    .heap = { .kind = isoline::binary::AbstractHeapType::Func },
                                    .address = 3 });
        auto const other = isoline::runtime::wordOf(
            isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Extern,
                                    .heap = { .kind = isoline::binary::AbstractHeapType::Extern },
                                    .address = 3 });
        for (auto const& [stored, row]:
             { std::pair { function,
                           uint64_t { 0x10'0000 + (3 * sizeof(isoline::runtime::FunctionDispatch)) } },
               std::pair { other, uint64_t { 0 } } })
        {
            variables[operationVariableOf(1)] = word(stored);
            auto const written = writtenOn(rowOf(Operation::StoreTableElement), variables, records);
            CHECK(written.get(SlotAt + slotLayout.wordOffset) == stored);
            CHECK(written.get(SlotAt + slotLayout.rowOffset) == row);
            CHECK(resultOn(rowOf(Operation::LoadTableElement), variables, written) == word(stored));
        }
    }

    SECTION("globals: the cell the runtime encodes (runtime::encodeValue()), both ways")
    {
        using isoline::runtime::Value;
        auto records = Records {};
        records.put(ContextAt + layoutOf(InstanceContextField::Globals).offset, TableOfAt);
        records.put(TableOfAt + 8, RecordAt);
        auto variables = contextVariables();
        variables[operationVariableOf(ImmediateField::Global)] = word(1);
        auto const reference =
            isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Struct,
                                    .heap = { .kind = isoline::binary::AbstractHeapType::Any },
                                    .address = 0x1234'5678 };
        struct Case
        {
            Type type;
            Value value;
            BitVector bits; ///< Its register's bits.
        };
        auto const cases = std::to_array<Case>({
            { Type::I32, isoline::runtime::I32 { 0x8765'4321 }, bitsOf(0x8765'4321, 128) },
            { Type::I64,
              isoline::runtime::I64 { 0x8765'4321'0FED'CBA9 },
              bitsOf(0x8765'4321'0FED'CBA9, 128) },
            { Type::F32, isoline::runtime::F32 { 0x7FC0'0001 }, bitsOf(0x7FC0'0001, 128) },
            { Type::F64,
              isoline::runtime::F64 { 0xFFF8'0000'0000'0001 },
              bitsOf(0xFFF8'0000'0000'0001, 128) },
            { Type::V128,
              isoline::runtime::V128 { .lanes = { 0x0011'2233'4455'6677, 0x8899'AABB'CCDD'EEFF } },
              BitVector { .low = 0x0011'2233'4455'6677, .high = 0x8899'AABB'CCDD'EEFF, .width = 128 } },
            { Type::Ref, reference, bitsOf(isoline::runtime::wordOf(reference), 128) },
        });
        for (auto const& each: cases)
        {
            CAPTURE(std::to_underlying(each.type));
            auto const cell = isoline::runtime::encodeValue(each.value);
            variables[operationVariableOf(0)] = each.bits;
            variables[operationTypeVariableOf(0)] = word(std::to_underlying(each.type));
            variables[operationVariableOf(ImmediateField::Type)] = word(std::to_underlying(each.type));
            auto const written = writtenOn(rowOf(Operation::StoreGlobal), variables, records);
            auto encoded = records;
            encoded.put(RecordAt, cell.words[0]);
            encoded.put(RecordAt + 8, cell.words[1]);
            // A number's store writes its own width: the rest of word 0 and word 1 are the cell's as they
            // were, which the runtime's cell holds zero (encodeValue()); compare what the value's width
            // covers.
            auto const width =
                isoline::compiler::intermediate::TypeTable[std::to_underlying(each.type)].bytes;
            auto const covered = each.type == Type::Ref ? std::size_t { 16 } : std::size_t { width };
            CHECK(std::ranges::equal(std::span(written.bytes).subspan(RecordAt, covered),
                                     std::span(encoded.bytes).subspan(RecordAt, covered)));
            CHECK(resultOn(rowOf(Operation::LoadGlobal), variables, encoded) == each.bits);
        }
    }

    SECTION("references: the words runtime::wordOf() gives")
    {
        using isoline::binary::AbstractHeapType;
        using isoline::runtime::Ref;
        using isoline::runtime::RefKind;
        using isoline::runtime::wordOf;
        auto variables = contextVariables();
        for (auto const heap: { AbstractHeapType::Func, AbstractHeapType::Extern, AbstractHeapType::None })
        {
            variables[operationVariableOf(ImmediateField::Heap)] = word(std::to_underlying(heap));
            CHECK(evaluate(rowOf(Operation::RefNull).nodes, *rowOf(Operation::RefNull).result, variables)
                  == word(wordOf(Ref { .kind = RefKind::Null, .heap = { .kind = heap }, .address = 0 })));
        }
        auto records = Records {};
        records.put(ContextAt + layoutOf(InstanceContextField::Functions).offset, TableOfAt);
        records.put(TableOfAt + (2 * sizeof(isoline::runtime::FuncAddr)),
                    0x00AB'CDEF,
                    sizeof(isoline::runtime::FuncAddr));
        variables[operationVariableOf(ImmediateField::Function)] = word(2);
        CHECK(resultOn(rowOf(Operation::RefFunc), variables, records)
              == word(wordOf(Ref { .kind = RefKind::Func,
                                   .heap = { .kind = AbstractHeapType::Func },
                                   .address = 0x00AB'CDEF })));

        auto const object =
            Ref { .kind = RefKind::Struct, .heap = { .kind = AbstractHeapType::Any }, .address = 0x40 };
        auto const viewed =
            Ref { .kind = RefKind::Struct, .heap = { .kind = AbstractHeapType::Extern }, .address = 0x40 };
        auto const null =
            Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeapType::None }, .address = 0 };
        auto const resultFor = [&](Operation operation, uint64_t first, uint64_t second = 0) {
            variables[operationVariableOf(0)] = word(first);
            variables[operationVariableOf(1)] = word(second);
            auto const row = rowOf(operation);
            return evaluate(row.nodes, *row.result, variables);
        };
        CHECK(resultFor(Operation::RefIsNull, wordOf(null)) == bitsOf(1, 32));
        CHECK(resultFor(Operation::RefIsNull, wordOf(object)) == bitsOf(0, 32));
        CHECK(resultFor(Operation::RefEq, wordOf(object), wordOf(viewed)) == bitsOf(1, 32));
        CHECK(resultFor(Operation::RefEq, wordOf(object), wordOf(null)) == bitsOf(0, 32));
        for (auto const top: { AbstractHeapType::Any, AbstractHeapType::Extern })
        {
            variables[operationVariableOf(ImmediateField::Heap)] = word(std::to_underlying(top));
            for (auto const& reference: { object, viewed, null })
                CHECK(resultFor(Operation::ConvertView, wordOf(reference))
                      == word(wordOf(isoline::runtime::viewedBy(reference, top))));
        }
        for (auto const value: { uint32_t { 0 },
                                 uint32_t { 1 },
                                 uint32_t { 0x3FFF'FFFF },
                                 uint32_t { 0x4000'0000 },
                                 uint32_t { 0xFFFF'FFFF } })
        {
            CAPTURE(value);
            auto const boxed = resultFor(Operation::RefI31, 0xDEAD'0000'0000'0000 | value);
            CHECK(boxed
                  == word(wordOf(Ref { .kind = RefKind::I31,
                                       .heap = { .kind = AbstractHeapType::Any },
                                       .address = value & 0x7FFF'FFFFU })));
            variables[operationVariableOf(ImmediateField::Extension)] =
                word(std::to_underlying(Extension::Zero));
            CHECK(resultFor(Operation::I31Get, boxed.low) == bitsOf(value & 0x7FFF'FFFFU, 32));
            variables[operationVariableOf(ImmediateField::Extension)] =
                word(std::to_underlying(Extension::Sign));
            auto const signedValue = static_cast<uint32_t>(static_cast<int32_t>(value << 1U) >> 1U);
            CHECK(resultFor(Operation::I31Get, boxed.low) == bitsOf(signedValue, 32));
        }
    }

    SECTION("the GC heap: fields and lengths off the heap's base, their reach held to its bound")
    {
        using isoline::compiler::GcHeapViewField;
        constexpr auto HeapAt = std::size_t { 7168 }; // the heap's base: a heap offset is past it
        auto records = Records {};
        records.put(StateAt + layoutOf(isoline::compiler::ExecutionStateField::GcHeap).offset, HeapViewAt);
        records.put(HeapViewAt + layoutOf(GcHeapViewField::Base).offset, HeapAt);
        records.put(HeapViewAt + layoutOf(GcHeapViewField::ActiveHalfStart).offset, 0x10, 4);
        records.put(HeapViewAt + layoutOf(GcHeapViewField::Bound).offset, 0x30);
        auto variables = contextVariables();
        CHECK(resultOn(rowOf(Operation::HeapBase), variables, records) == word(HeapAt));

        // An array at heap offset 0x20: its length in its header, then a field at offset 16.
        constexpr auto Array = uint64_t { 0x20 };
        records.put(HeapAt + Array + isoline::garbagecollection::ArrayLengthOffset, 9, 4);
        variables[operationVariableOf(0)] = word(HeapAt);
        variables[operationVariableOf(1)] =
            word((Array << 32U) | std::to_underlying(isoline::runtime::RefKind::Array));
        auto const length = rowOf(Operation::ArrayLength);
        CHECK(length.trap == isoline::runtime::TrapCode::HeapCorrupted);
        CHECK(resultOn(length, variables, records) == bitsOf(9, 32));
        CHECK(evaluate(length.nodes, *length.trapsWhen, variables, records.bytes) == bitsOf(0, 1));

        variables[operationVariableOf(ImmediateField::Offset)] = word(16);
        variables[operationVariableOf(ImmediateField::Size)] = word(4);
        variables[operationVariableOf(ImmediateField::Type)] = word(std::to_underlying(Type::I32));
        variables[operationVariableOf(2)] = word(0xCAFE'F00D);
        auto const store = rowOf(Operation::StoreField);
        auto const load = rowOf(Operation::LoadField);
        auto const written = writtenOn(store, variables, records);
        CHECK(written.get(HeapAt + Array + 16, 4) == 0xCAFE'F00D);
        CHECK(resultOn(load, variables, written) == bitsOf(0xCAFE'F00D, 128));
        // Its reach: 0x20 - 0x10 + 16 + 4 = 0x24, within the bound 0x30; at offset 32 it passes it.
        CHECK(evaluate(load.nodes, *load.trapsWhen, variables, records.bytes) == bitsOf(0, 1));
        variables[operationVariableOf(ImmediateField::Offset)] = word(32);
        CHECK(evaluate(load.nodes, *load.trapsWhen, variables, records.bytes) == bitsOf(1, 1));
        CHECK(evaluate(store.nodes, *store.trapsWhen, variables, records.bytes) == bitsOf(1, 1));
        // An object below the active half's start wraps in 32 bits, far past the bound.
        variables[operationVariableOf(ImmediateField::Offset)] = word(0);
        variables[operationVariableOf(1)] = word(uint64_t { 0x8 } << 32U);
        CHECK(evaluate(load.nodes, *load.trapsWhen, variables, records.bytes) == bitsOf(1, 1));
    }
}

TEST_CASE("OperationMeanings.everyMemoryOperationHasAMeaning")
{
    // Stage 6's operations (#540) but those whose lowering calls a stub (allocateStruct, allocateArray,
    // bulkArray, copyArrayInline: their contracts are #541's) and the vector accesses (stage 3's). What a
    // module's types decide (reserveObject's and reserveArray's kind, testCast's referent and display depth)
    // their meanings read as OperationContext::TypeKind and ::TypeDepth.
    for (auto const operation: { Operation::Load,
                                 Operation::Store,
                                 Operation::MemoryBase,
                                 Operation::MemoryBound,
                                 Operation::LoadTableElement,
                                 Operation::StoreTableElement,
                                 Operation::TableSize,
                                 Operation::LoadDispatchType,
                                 Operation::TypeId,
                                 Operation::RefNull,
                                 Operation::RefFunc,
                                 Operation::RefIsNull,
                                 Operation::LoadGlobal,
                                 Operation::StoreGlobal,
                                 Operation::HeapBase,
                                 Operation::LoadField,
                                 Operation::StoreField,
                                 Operation::WriteBarrier,
                                 Operation::ArrayLength,
                                 Operation::RefEq,
                                 Operation::RefI31,
                                 Operation::I31Get,
                                 Operation::ConvertView,
                                 Operation::ReserveObject,
                                 Operation::ReserveArray,
                                 Operation::TestCast })
    {
        CAPTURE(isoline::compiler::intermediate::nameOf(operation));
        auto const row = meaningOf(operation);
        REQUIRE(row.has_value());
        CHECK(row->order == MemoryOrder::Plain);
        // What writes memory states its writes; a write barrier (BarrierKind::None's) writes nothing; an
        // allocation's fast path, a Poll, writes the heap's bump pointer and the stored countdown.
        auto const reserves = operation == Operation::ReserveObject || operation == Operation::ReserveArray;
        auto const writes = reserves
                            || isoline::compiler::intermediate::effectOf(operation)
                                   == isoline::compiler::intermediate::Effect::WritesMemory;
        CHECK(row->effects.empty() == (!writes || operation == Operation::WriteBarrier));
    }
    auto const barrier = rowOf(Operation::WriteBarrier);
    CHECK_FALSE(barrier.result.has_value());
    CHECK_FALSE(barrier.trapsWhen.has_value());
}

TEST_CASE("OperationMeanings.allocationsAndCastsAgreeWithTheRuntime")
{
    // reserve_object and reserve_array (#540): the object's word, the bump pointer and the countdown as the
    // runtime's allocation charges them (runtime::stepsCharged(), D5), where the heap's room, the countdown
    // and the interrupt flag allow it, and nothing moved elsewhere; test_cast: an abstract heap's kinds as
    // runtime::CastTable and the lowering's kindsAcceptedBy() name them, a defined type's by the referent's
    // supertype display (D11), its header's reach held to the heap's bound.
    using isoline::binary::AbstractHeapType;
    using isoline::compiler::ExecutionStateField;
    using isoline::compiler::GcHeapViewField;
    using isoline::compiler::InstanceContextField;
    using isoline::compiler::layoutOf;
    using isoline::runtime::Ref;
    using isoline::runtime::RefKind;
    using isoline::runtime::wordOf;
    constexpr auto FlagAt = std::size_t { 6400 };      // the step word
    constexpr auto DisplaysAt = std::size_t { 6464 };  // the display entries, by TypeId
    constexpr auto AncestorsAt = std::size_t { 6592 }; // their ancestors, four TypeIds each
    constexpr auto RowsAt = std::size_t { 6720 };      // the store's dispatch rows
    constexpr auto TypeIdsAt = std::size_t { 2560 };   // the instance's TypeIds, by type index
    constexpr auto HeapAt = std::size_t { 7168 };      // the GC heap's base
    auto records = Records {};
    records.put(StateAt + layoutOf(ExecutionStateField::GcHeap).offset, HeapViewAt);
    records.put(StateAt + layoutOf(ExecutionStateField::InterruptFlag).offset, FlagAt);
    records.put(FlagAt, isoline::runtime::Interrupter::RunningStepWord);
    auto variables = contextVariables();

    SECTION("reserve_object and reserve_array")
    {
        constexpr auto Bump = uint64_t { 0x200 };
        records.put(HeapViewAt + layoutOf(GcHeapViewField::Bump).offset, Bump);
        records.put(HeapViewAt + layoutOf(GcHeapViewField::Limit).offset, 0x260);
        records.put(StateAt + layoutOf(ExecutionStateField::StepsLeft).offset, 100);
        auto const bumpAfter = [&](Records const& written) {
            return written.get(HeapViewAt + layoutOf(GcHeapViewField::Bump).offset);
        };
        auto const stepsAfter = [&](Records const& written) {
            return written.get(StateAt + layoutOf(ExecutionStateField::StepsLeft).offset);
        };
        struct Case
        {
            Operation operation;
            RefKind kind;
            uint64_t bytes;
        };
        for (auto const& each: { Case { Operation::ReserveObject, RefKind::Struct, 24 },
                                 Case { Operation::ReserveObject, RefKind::Array, 0x60 },
                                 Case { Operation::ReserveArray, RefKind::Array, 40 },
                                 Case { Operation::ReserveArray, RefKind::Array, 0x61 } })
        {
            CAPTURE(std::to_underlying(each.kind), each.bytes);
            auto const row = rowOf(each.operation);
            variables[operationVariableOf(OperationContext::TypeKind)] = word(std::to_underlying(each.kind));
            variables[operationVariableOf(ImmediateField::Bytes)] = word(each.bytes);
            variables[operationVariableOf(0)] = word(each.bytes);
            auto const fits = Bump + each.bytes <= 0x260;
            auto const steps =
                isoline::runtime::stepsCharged(isoline::runtime::StepCharge::PerAllocationUnit, each.bytes);
            auto const expected = fits ? wordOf(Ref { .kind = each.kind,
                                                      .heap = { .kind = AbstractHeapType::Any },
                                                      .address = static_cast<uint32_t>(Bump) })
                                       : 0;
            CHECK(resultOn(row, variables, records) == word(expected));
            auto const written = writtenOn(row, variables, records);
            CHECK(bumpAfter(written) == (fits ? Bump + each.bytes : Bump));
            CHECK(stepsAfter(written) == (fits ? 100 - steps : 100));
            // Steps short of the charge, or an interrupt flagged: no object, nothing moved.
            auto starved = records;
            starved.put(StateAt + layoutOf(ExecutionStateField::StepsLeft).offset, steps - 1);
            CHECK(resultOn(row, variables, starved) == word(0));
            CHECK(stepsAfter(writtenOn(row, variables, starved)) == steps - 1);
            auto interrupted = records;
            interrupted.put(FlagAt, isoline::runtime::Interrupter::InterruptedStepWord);
            CHECK(resultOn(row, variables, interrupted) == word(0));
            CHECK(bumpAfter(writtenOn(row, variables, interrupted)) == Bump);
        }
    }

    SECTION("test_cast to an abstract heap")
    {
        auto const row = rowOf(Operation::TestCast);
        for (auto const& heap: isoline::validate::HeapTable)
        {
            if (heap.rank == isoline::validate::HeapRank::Defined)
                continue;
            variables[operationVariableOf(ImmediateField::CastHeap)] = word(std::to_underlying(heap.kind));
            for (auto const nullable: { isoline::binary::Nullable::No, isoline::binary::Nullable::Yes })
            {
                variables[operationVariableOf(ImmediateField::Nullable)] = word(std::to_underlying(nullable));
                auto const accepted = isoline::compiler::kindsAcceptedBy(heap.kind, nullable);
                for (auto const kind:
                     std::views::iota(0U, std::to_underlying(isoline::runtime::LastRefKind) + 1U))
                {
                    CAPTURE(std::to_underlying(heap.kind), std::to_underlying(nullable), kind);
                    variables[operationVariableOf(1)] = word((uint64_t { 0x30 } << 32U) | kind);
                    auto const passes = ((accepted >> kind) & 1U) != 0;
                    CHECK(resultOn(row, variables, records) == bitsOf(passes ? 1 : 0, 32));
                    CHECK(evaluate(row.nodes, *row.trapsWhen, variables, records.bytes) == bitsOf(0, 1));
                    // An abstract heap between the top and the bottom passes what runtime::CastTable lists.
                    if (heap.rank == isoline::validate::HeapRank::Abstract && kind != 0)
                        CHECK(passes
                              == std::ranges::any_of(isoline::runtime::CastTable, [&](auto const& cast) {
                                     return cast.heap == heap.kind && std::to_underlying(cast.kind) == kind;
                                 }));
                }
            }
        }
    }

    SECTION("test_cast to a defined type")
    {
        // TypeIds 1 (A), 2 (B, declared below A), 3 (C, an array type) and 4 (F, a function type), at type
        // indices 0 to 3; 0 is the zero word's, which no type has.
        struct Type
        {
            uint32_t id;
            RefKind kind;
            std::vector<uint32_t> ancestors;
        };
        auto const types = std::array { Type { 0, RefKind::Null, { 0 } },
                                        Type { 1, RefKind::Struct, { 1 } },
                                        Type { 2, RefKind::Struct, { 1, 2 } },
                                        Type { 3, RefKind::Array, { 3 } },
                                        Type { 4, RefKind::Func, { 4 } } };
        records.put(ContextAt + layoutOf(InstanceContextField::TypeIds).offset, TypeIdsAt);
        for (auto const& type: types)
        {
            auto const ancestors = AncestorsAt + (std::size_t { type.id } * 16U);
            for (auto const [depth, ancestor]: core::views::enumerate(type.ancestors))
                records.put(ancestors + (depth * sizeof(isoline::runtime::TypeId)), ancestor, 4);
            auto const entry = DisplaysAt + (type.id * sizeof(isoline::runtime::DisplayEntry));
            records.put(entry + layoutOf(isoline::compiler::DisplayEntryField::Ancestors).offset, ancestors);
            records.put(entry + layoutOf(isoline::compiler::DisplayEntryField::Depth).offset,
                        type.ancestors.size() - 1,
                        4);
            if (type.id != 0)
                records.put(TypeIdsAt + ((type.id - 1) * sizeof(isoline::runtime::TypeId)), type.id, 4);
        }
        records.put(HeapViewAt + layoutOf(GcHeapViewField::Displays).offset, DisplaysAt);
        records.put(HeapViewAt + layoutOf(GcHeapViewField::Zero).offset, 0);
        records.put(HeapViewAt + layoutOf(GcHeapViewField::ActiveHalfStart).offset, 0x10, 4);
        records.put(HeapViewAt + layoutOf(GcHeapViewField::Bound).offset, 0x100);
        records.put(StateAt + layoutOf(ExecutionStateField::DispatchRows).offset, RowsAt);
        // A struct of B at heap offset 0x20, an array of C at 0x40, a struct of A past the bound at 0x200,
        // and function 1 of F.
        records.put(HeapAt + 0x20 + isoline::garbagecollection::ObjectTypeIdOffset, 2, 4);
        records.put(HeapAt + 0x40 + isoline::garbagecollection::ObjectTypeIdOffset, 3, 4);
        records.put(HeapAt + 0x200 + isoline::garbagecollection::ObjectTypeIdOffset, 1, 4);
        records.put(RowsAt + sizeof(isoline::runtime::FunctionDispatch)
                        + layoutOf(isoline::compiler::FunctionDispatchField::TypeId).offset,
                    4,
                    4);
        struct Referent
        {
            uint64_t word = 0;
            uint32_t id = 0; ///< Its TypeId; 0 for none.
            bool beyondBound = false;
        };
        auto const referents = std::array {
            Referent { wordOf(Ref { .kind = RefKind::Struct,
                                    .heap = { .kind = AbstractHeapType::Any },
                                    .address = 0x20 }),
                       2 },
            Referent { wordOf(Ref { .kind = RefKind::Array,
                                    .heap = { .kind = AbstractHeapType::Any },
                                    .address = 0x40 }),
                       3 },
            Referent { wordOf(Ref {
                           .kind = RefKind::Func, .heap = { .kind = AbstractHeapType::Func }, .address = 1 }),
                       4 },
            Referent {
                wordOf(Ref { .kind = RefKind::I31, .heap = { .kind = AbstractHeapType::Any }, .address = 5 }),
                0 },
            Referent { wordOf(Ref {
                           .kind = RefKind::Null, .heap = { .kind = AbstractHeapType::None }, .address = 0 }),
                       0 },
            Referent { wordOf(Ref { .kind = RefKind::Struct,
                                    .heap = { .kind = AbstractHeapType::Any },
                                    .address = 0x200 }),
                       1,
                       true },
        };
        auto const row = rowOf(Operation::TestCast);
        variables[operationVariableOf(0)] = word(HeapAt);
        variables[operationVariableOf(ImmediateField::CastHeap)] =
            word(std::to_underlying(AbstractHeapType::Concrete));
        for (auto const& target: std::span(types).subspan(1))
            for (auto const nullable: { isoline::binary::Nullable::No, isoline::binary::Nullable::Yes })
                for (auto const& referent: referents)
                {
                    CAPTURE(target.id, std::to_underlying(nullable), referent.word);
                    variables[operationVariableOf(ImmediateField::TypeIndex)] = word(target.id - 1);
                    variables[operationVariableOf(ImmediateField::Nullable)] =
                        word(std::to_underlying(nullable));
                    variables[operationVariableOf(OperationContext::TypeKind)] =
                        word(std::to_underlying(target.kind));
                    variables[operationVariableOf(OperationContext::TypeDepth)] =
                        word(target.ancestors.size() - 1);
                    variables[operationVariableOf(1)] = word(referent.word);
                    // The display check (runtime::isSubtypeByDisplay()): B is declared below A.
                    auto const below = referent.id == target.id || (referent.id == 2 && target.id == 1);
                    auto const isNull = (referent.word & 0xFFU) == 0;
                    auto const passes = isNull ? nullable == isoline::binary::Nullable::Yes : below;
                    CHECK(resultOn(row, variables, records) == bitsOf(passes ? 1 : 0, 32));
                    // An object's header past the heap's bound traps HeapCorrupted, but under a function's
                    // cast.
                    auto const traps = referent.beyondBound && target.kind != RefKind::Func;
                    CHECK(evaluate(row.nodes, *row.trapsWhen, variables, records.bytes)
                          == bitsOf(traps ? 1 : 0, 1));
                }
    }
}

TEST_CASE("OperationMeanings.vectorAccessesAgreeWithTheirLanes")
{
    // load_vector, load_lane and store_lane (#540) against the lanes as the Wasm spec forms them, byte by
    // byte, little-endian: each VectorLoad, each lane width and every lane of it.
    using isoline::compiler::intermediate::VectorLoad;
    using isoline::compiler::intermediate::VectorLoadTable;
    auto image = Image {};
    for (auto const index: std::views::iota(std::size_t { 0 }, image.bytes.size()))
        image.bytes[index] = static_cast<uint8_t>(0x80U + (index * 7U));
    auto const* const at = image.bytes.data() + AccessAddress;
    auto const vectorOf = [](std::array<uint8_t, 16> const& bytes) {
        return BitVector { .low = littleEndianOf(bytes, 8),
                           .high = littleEndianOf(std::span(bytes).subspan(8), 8),
                           .width = 128 };
    };

    SECTION("load_vector: the bytes, a splat, the low lane zero-extended or eight bytes' lanes widened")
    {
        auto const load = rowOf(Operation::LoadVector);
        CHECK(load.order == MemoryOrder::Plain);
        CHECK(load.effects.empty());
        for (auto const& row: VectorLoadTable)
        {
            CAPTURE(row.name);
            auto expected = std::array<uint8_t, 16> {};
            auto const form = std::to_underlying(row.load);
            if (row.load == VectorLoad::Plain)
                std::memcpy(expected.data(), at, 16);
            else if (row.load >= VectorLoad::Splat8 && row.load <= VectorLoad::Splat64)
                for (auto const index: std::views::iota(std::size_t { 0 }, expected.size()))
                    expected[index] = at[index % row.bytes];
            else if (row.load == VectorLoad::Zero32 || row.load == VectorLoad::Zero64)
                std::memcpy(expected.data(), at, row.bytes);
            else
            {
                auto const widened = static_cast<unsigned>(form - std::to_underlying(VectorLoad::Extend8x8S));
                auto const from = std::size_t { 1 } << (widened / 2U);
                auto const isSigned = widened % 2U == 0;
                for (auto const lane: std::views::iota(std::size_t { 0 }, 8 / from))
                {
                    auto const top = at[(lane * from) + from - 1];
                    auto const fill = isSigned && (top & 0x80U) != 0 ? uint8_t { 0xFF } : uint8_t { 0 };
                    for (auto const byte: std::views::iota(std::size_t { 0 }, 2 * from))
                        expected[(lane * 2 * from) + byte] = byte < from ? at[(lane * from) + byte] : fill;
                }
            }
            auto variables = Variables {};
            variables[operationVariableOf(0)] = word(AccessAddress);
            variables[operationVariableOf(ImmediateField::Size)] = word(row.bytes);
            variables[operationVariableOf(ImmediateField::VectorLoad)] =
                BitVector { .low = form, .width = 8 };
            CHECK(resultOf(load, variables, image) == vectorOf(expected));
        }
    }

    SECTION("load_lane and store_lane: one lane of 1, 2, 4 or 8 bytes, each lane of the vector")
    {
        auto const loadLane = rowOf(Operation::LoadLane);
        auto const storeLane = rowOf(Operation::StoreLane);
        CHECK(loadLane.effects.empty());
        CHECK_FALSE(storeLane.result.has_value());
        auto vector = std::array<uint8_t, 16> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, vector.size()))
            vector[index] = static_cast<uint8_t>(0x11U * (index + 1));
        for (auto const bytes: { std::size_t { 1 }, std::size_t { 2 }, std::size_t { 4 }, std::size_t { 8 } })
            for (auto const lane: std::views::iota(std::size_t { 0 }, 16 / bytes))
            {
                CAPTURE(bytes, lane);
                auto variables = Variables {};
                variables[operationVariableOf(0)] = word(AccessAddress);
                variables[operationVariableOf(1)] = vectorOf(vector);
                variables[operationVariableOf(ImmediateField::Size)] = word(bytes);
                variables[operationVariableOf(ImmediateField::Lane)] = word(lane);
                auto loaded = vector;
                std::memcpy(loaded.data() + (lane * bytes), at, bytes);
                CHECK(resultOf(loadLane, variables, image) == vectorOf(loaded));
                auto stored = image;
                std::memcpy(stored.bytes.data() + AccessAddress, vector.data() + (lane * bytes), bytes);
                CHECK(writtenBy(storeLane, variables, image).bytes == stored.bytes);
            }
    }
}
