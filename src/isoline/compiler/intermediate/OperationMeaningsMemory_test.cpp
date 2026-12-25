// SPDX-License-Identifier: Apache-2.0
// The meanings of the atomic operations (#539, OperationMeaningsAtomic.def) and of the memory, table, global,
// reference and heap operations (#540, OperationMeaningsMemory.def), held to what the runtime does: the value
// each returns and the bytes each writes (#528's E7), on small memory images.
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
#include <isoline/compiler/intermediate/OperationMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/runtime/AtomicKernels.hpp>

using isoline::binary::AtomicOperation;
using isoline::compiler::intermediate::ImmediateField;
using isoline::compiler::intermediate::meaningOf;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationMeaning;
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

/// An image whose bytes at AccessAddress hold @p value and whose others a pattern, so that a write past its
/// width shows.
Image imageHolding(uint64_t value, unsigned bytes)
{
    auto image = Image {};
    for (auto const index: std::views::iota(std::size_t { 0 }, image.bytes.size()))
        image.bytes[index] = static_cast<uint8_t>(0xA5U ^ index);
    std::memcpy(image.bytes.data() + AccessAddress, &value, bytes);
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
