// SPDX-License-Identifier: Apache-2.0
#pragma once

// Which operation of the intermediate representation each vector instruction is (P5b Task 18): the row
// SimdOperations.def generated from Opcodes.def for one without an immediate, or the hand-written row of its
// form for one with an immediate. Translation reads it (translation/VectorTranslation.hpp); a relaxed
// instruction's row here is its deterministic operation, which RelaxedTranslationTable pairs with its
// production one.

#include <array>
#include <cstddef>
#include <optional>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>

namespace isoline::compiler::intermediate
{

/// The first row SimdOperations.def generates, in Operation order: its rows follow it, one per vector
/// instruction without an immediate, in Opcodes.def's order.
inline constexpr auto FirstGeneratedVectorOperation = Operation::I8x16Swizzle;

/// Whether @p info is an instruction of SIMD or relaxed SIMD.
[[nodiscard]] constexpr bool isVectorInstruction(binary::OpcodeInfo const& info) noexcept
{
    return info.proposal == Feature::Simd || info.proposal == Feature::RelaxedSimd;
}

namespace detail
{
    /// The hand-written row of the form of vector instruction @p info, which takes an immediate:
    /// v128.const, i8x16.shuffle, a lane's extract or replace (by whether it gives a V128), and a memory
    /// access, by binary::MemoryAccessTable's direction and shape.
    [[nodiscard]] consteval Operation vectorFormOf(binary::OpcodeInfo const& info) noexcept
    {
        switch (info.immediate)
        {
            case binary::ImmediateKind::V128Const: return Operation::V128Const;
            case binary::ImmediateKind::Shuffle: return Operation::Shuffle;
            case binary::ImmediateKind::LaneIndex:
                return binary::signatureInfo(info.signature).resultKinds().front() == binary::ValueKind::V128
                           ? Operation::ReplaceLane
                           : Operation::ExtractLane;
            default: break;
        }
        auto const* access = binary::memoryAccessOf(info.opcode);
        auto const lane = access->shape == binary::VectorShape::Lane;
        if (access->access == binary::MemoryAccessKind::Store)
            return lane ? Operation::StoreLane : Operation::Store;
        return lane ? Operation::LoadLane : Operation::LoadVector;
    }

    /// Per Opcode, its vector operation; Removed for an instruction that is no vector one. The generated
    /// rows are taken in order, one per vector instruction without an immediate.
    inline constexpr auto VectorOperations = []() consteval {
        auto operations = std::array<Operation, binary::OpcodeCount> {};
        auto next = std::to_underlying(FirstGeneratedVectorOperation);
        for (auto const& info: binary::OpcodeTable)
        {
            if (!isVectorInstruction(info))
                continue;
            operations[std::to_underlying(info.opcode)] = info.immediate == binary::ImmediateKind::None
                                                              ? static_cast<Operation>(next++)
                                                              : vectorFormOf(info);
        }
        return operations;
    }();
} // namespace detail

static_assert(
    [] {
        // Each generated row is its instruction's: spelled as its text, in Opcodes.def's order, and the last
        // generated row is the last operation.
        auto last = std::to_underlying(FirstGeneratedVectorOperation);
        for (auto const& info: binary::OpcodeTable)
        {
            if (!isVectorInstruction(info) || info.immediate != binary::ImmediateKind::None)
                continue;
            auto const operation = detail::VectorOperations[std::to_underlying(info.opcode)];
            if (operationRow(operation).text != info.text)
                return false;
            last = std::to_underlying(operation);
        }
        return last == std::to_underlying(LastOperation);
    }(),
    "SimdOperations.def must hold one row per vector instruction without an immediate, in Opcodes.def's "
    "order, and be Operations.def's last rows");

namespace detail
{
    /// How many rows SimdOperations.def generates: FirstGeneratedVectorOperation through LastOperation.
    inline constexpr auto GeneratedVectorOperationCount = std::size_t { std::to_underlying(LastOperation) }
                                                          - std::to_underlying(FirstGeneratedVectorOperation)
                                                          + 1;

    /// Per generated row, from FirstGeneratedVectorOperation on, the instruction it was generated from.
    inline constexpr auto GeneratedFrom = [] {
        auto opcodes = std::array<binary::Opcode, GeneratedVectorOperationCount> {};
        auto next = std::size_t { 0 };
        for (auto const& info: binary::OpcodeTable)
            if (isVectorInstruction(info) && info.immediate == binary::ImmediateKind::None
                && next < opcodes.size())
                opcodes[next++] = info.opcode;
        return opcodes;
    }();
} // namespace detail

/// The instruction SimdOperations.def generated @p operation from: the inverse of vectorOperationOf() over
/// its rows, which constant folding evaluates by the instruction's numerics kernel.
/// @param operation Any operation.
/// @return Its instruction; none for an operation SimdOperations.def did not generate.
[[nodiscard]] constexpr std::optional<binary::Opcode> generatedFromOf(Operation operation) noexcept
{
    auto const first = std::to_underlying(FirstGeneratedVectorOperation);
    if (std::to_underlying(operation) < first)
        return std::nullopt;
    return detail::GeneratedFrom[std::to_underlying(operation) - first];
}

/// The operation of vector instruction @p opcode.
/// @param opcode Any instruction.
/// @return Its operation, a relaxed one's deterministic operation; none for an instruction of neither SIMD
/// nor
///         relaxed SIMD.
[[nodiscard]] constexpr std::optional<Operation> vectorOperationOf(binary::Opcode opcode) noexcept
{
    auto const operation = detail::VectorOperations[std::to_underlying(opcode)];
    if (operation == Operation::Removed)
        return std::nullopt;
    return operation;
}

} // namespace isoline::compiler::intermediate
