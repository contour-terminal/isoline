// SPDX-License-Identifier: Apache-2.0
#pragma once

// Where a guard's meaning (intermediate/OperationMeanings.def) traps, on the concrete inputs a target's tests
// run its row on: so that each target's clamp is checked against the meaning's trap condition, which
// ClampRule::OnTrapCondition says it is, bit for bit (#536).

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>

namespace isoline::compiler::intermediate::testing
{

namespace detail
{
    /// The values of every variable an operation's meaning may name.
    using MeaningVariables =
        std::array<machine::BitVector, operationVariableOf(OperationContext::MemoryMinimum) + 1U>;

    /// The 64-bit value @p bits as a variable.
    [[nodiscard]] constexpr machine::BitVector wordOf(uint64_t bits) noexcept
    {
        return machine::BitVector { .low = bits, .width = 64 };
    }

    /// Whether the meaning of @p operation traps on @p variables, its Load nodes reading @p memory.
    [[nodiscard]] inline bool trapsOn(Operation operation,
                                      MeaningVariables const& variables,
                                      std::span<uint8_t const> memory)
    {
        auto const meaning = meaningOf(operation);
        Require(meaning.has_value() && meaning->trapsWhen.has_value());
        return machine::evaluate(meaning->nodes, *meaning->trapsWhen, variables, memory).low != 0;
    }

    /// Writes the @p bytes low bytes of @p value at @p address of @p memory, little-endian.
    inline void write(std::vector<uint8_t>& memory, uint64_t address, uint64_t value, std::size_t bytes)
    {
        Require(address + bytes <= memory.size());
        for (auto const byte: std::views::iota(std::size_t { 0 }, bytes))
            memory[address + byte] = static_cast<uint8_t>(value >> (8U * byte));
    }
} // namespace detail

/// What a guard's meaning gives under SpectreGuard::Enabled, past its trap: whether it clamps (where it
/// traps, for ClampRule::OnTrapCondition; where its clampWhen holds, for OwnCondition), and its value, the
/// clamped result where it clamps, else its result.
struct GuardOutcome
{
    bool traps = false;  ///< Whether its trap condition holds.
    bool clamps = false; ///< Whether it clamps.
    uint64_t value = 0;  ///< What it gives.
};

/// What the meaning of the guard @p operation gives on @p variables, its Load nodes reading @p memory.
[[nodiscard]] inline GuardOutcome guardOutcomeOf(
    Operation operation,
    std::array<machine::BitVector, operationVariableOf(OperationContext::MemoryMinimum) + 1U> const&
        variables,
    std::span<uint8_t const> memory = {})
{
    auto const meaning = meaningOf(operation);
    Require(meaning.has_value() && meaning->result.has_value() && meaning->clampedResult.has_value());
    auto const holds = [&](std::optional<uint16_t> node) {
        return node.has_value() && machine::evaluate(meaning->nodes, *node, variables, memory).low != 0;
    };
    auto outcome = GuardOutcome { .traps = holds(meaning->trapsWhen) };
    outcome.clamps = meaning->clamp == ClampRule::OnTrapCondition ? outcome.traps : holds(meaning->clampWhen);
    outcome.value =
        machine::evaluate(
            meaning->nodes, outcome.clamps ? *meaning->clampedResult : *meaning->result, variables, memory)
            .low;
    return outcome;
}

/// The variables of a memory guard's meaning: an index of @p indexType, its register's bits @p index, the
/// memory at @p base of @p bound bytes, its declared minimum @p minimum (0 where unknown), an access at
/// @p offset of @p span bytes.
[[nodiscard]] inline std::array<machine::BitVector, operationVariableOf(OperationContext::MemoryMinimum) + 1U>
memoryGuardVariables(Type indexType,
                     uint64_t index,
                     uint64_t base,
                     uint64_t bound,
                     uint64_t offset,
                     uint64_t span,
                     uint64_t minimum)
{
    auto variables = detail::MeaningVariables {};
    variables[operationVariableOf(0U)] = detail::wordOf(index);
    variables[operationTypeVariableOf(0U)] =
        machine::BitVector { .low = std::to_underlying(indexType), .width = 8 };
    variables[operationVariableOf(1U)] = detail::wordOf(base);
    variables[operationVariableOf(2U)] = detail::wordOf(bound);
    variables[operationVariableOf(ImmediateField::Offset)] = detail::wordOf(offset);
    variables[operationVariableOf(ImmediateField::Span)] = detail::wordOf(span);
    variables[operationVariableOf(OperationContext::MemoryMinimum)] = detail::wordOf(minimum);
    return variables;
}

/// Whether the meaning of the memory guard @p operation (checkMemory, checkMemoryIndex, checkMemoryContained)
/// traps.
/// @param operation The guard.
/// @param indexType The index's type: the memory's address type.
/// @param index The index register's bits, high half included.
/// @param bound The memory's bytes.
/// @param offset The static offset.
/// @param span The access's width.
/// @return Whether it traps.
[[nodiscard]] inline bool memoryGuardTraps(
    Operation operation, Type indexType, uint64_t index, uint64_t bound, uint64_t offset, uint64_t span)
{
    auto variables = detail::MeaningVariables {};
    variables[operationVariableOf(0U)] = detail::wordOf(index);
    variables[operationTypeVariableOf(0U)] =
        machine::BitVector { .low = std::to_underlying(indexType), .width = 8 };
    variables[operationVariableOf(1U)] = detail::wordOf(0x10'0000);
    variables[operationVariableOf(2U)] = detail::wordOf(bound);
    variables[operationVariableOf(ImmediateField::Offset)] = detail::wordOf(offset);
    variables[operationVariableOf(ImmediateField::Span)] = detail::wordOf(span);
    return detail::trapsOn(operation, variables, {});
}

/// Whether checkTable's meaning traps on table 0, whose view the instance context holds.
/// @param indexType The index's type: the table's address type.
/// @param index The index register's bits, high half included.
/// @param size The table's size.
/// @return Whether it traps.
[[nodiscard]] inline bool tableGuardTraps(Type indexType, uint64_t index, uint64_t size)
{
    constexpr auto View = uint64_t { 4'096 };
    auto memory = std::vector<uint8_t>(View + 64);
    Require(layoutOf(InstanceContextField::Table0).offset + sizeof(uint64_t) <= View);
    detail::write(memory, layoutOf(InstanceContextField::Table0).offset, View, sizeof(uint64_t));
    detail::write(memory, View + layoutOf(TableViewField::Size).offset, size, sizeof(uint64_t));
    auto variables = detail::MeaningVariables {};
    variables[operationVariableOf(0U)] = detail::wordOf(index);
    variables[operationTypeVariableOf(0U)] =
        machine::BitVector { .low = std::to_underlying(indexType), .width = 8 };
    variables[operationVariableOf(ImmediateField::Table)] = detail::wordOf(0);
    variables[operationVariableOf(OperationContext::InstanceContext)] = detail::wordOf(0);
    return detail::trapsOn(Operation::CheckTable, variables, memory);
}

/// Whether checkArrayIndex's meaning traps on an array of @p length elements.
/// @param index The index register's bits, high half included.
/// @param length The array's length, which its header holds.
/// @return Whether it traps.
[[nodiscard]] inline bool arrayGuardTraps(uint64_t index, uint32_t length)
{
    constexpr auto HeapBase = uint64_t { 1'024 };
    constexpr auto ArrayOffset = uint64_t { 256 };
    auto memory = std::vector<uint8_t>(HeapBase + ArrayOffset + 64);
    detail::write(
        memory, HeapBase + ArrayOffset + garbagecollection::ArrayLengthOffset, length, sizeof(length));
    auto variables = detail::MeaningVariables {};
    variables[operationVariableOf(0U)] = detail::wordOf(HeapBase);
    variables[operationVariableOf(1U)] = detail::wordOf(ArrayOffset << RefWordAddressShift);
    variables[operationVariableOf(2U)] = detail::wordOf(index);
    variables[operationVariableOf(ImmediateField::Size)] = detail::wordOf(8);
    return detail::trapsOn(Operation::CheckArrayIndex, variables, memory);
}

} // namespace isoline::compiler::intermediate::testing
