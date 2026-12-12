// SPDX-License-Identifier: Apache-2.0
#pragma once

// The canonical x86-64 epilogue of a frame, as the assembler encodes it from the frame's records: the one
// shape every generated frame leaves through, and the one an unwinder recognizes (FrameDescription_test,
// Lowering_test, UnwindExecuted_test). Test support, linked into no shipped binary.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory_resource>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>

namespace isoline::compiler::x86_64::testing
{

/// The canonical epilogue of the frame whose records are @p records: `add rsp, k` back to its n pushes after
/// rbp's over the k bytes it allocated below them (frameBodyBytes() past the pushes; none where k is 0), the
/// pops in reverse, `pop rbp`, `ret`.
/// @param records The frame's records, in prologue order.
/// @return Its bytes.
[[nodiscard]] inline std::vector<uint8_t> canonicalEpilogueOf(std::span<UnwindRecord const> records)
{
    auto pushes = std::vector<uint8_t> {};
    for (auto const& record: records)
        if (record.operation == UnwindOperation::PushNonvolatile
            && record.registerNumber != std::to_underlying(Gpr::Rbp))
            pushes.push_back(record.registerNumber);
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = machine::CodeBuffer { memory };
    auto assembler = Assembler { buffer, {}, nullptr };
    if (auto const allocated = frameBodyBytes(records) - (uint64_t { 8 } * pushes.size()); allocated != 0)
        assembler.emit(Mnemonic::Add64RI,
                       { physicalOperand(Gpr::Rsp), immediate(static_cast<int64_t>(allocated)) });
    for (auto const reg: pushes | std::views::reverse)
        assembler.emit(Mnemonic::Pop64R, { physicalOperand(static_cast<Gpr>(reg)) });
    assembler.emit(Mnemonic::Pop64R, { physicalOperand(Gpr::Rbp) });
    assembler.emit(Mnemonic::Ret, {});
    REQUIRE_FALSE(assembler.failure().has_value());
    return { buffer.bytes().begin(), buffer.bytes().end() };
}

} // namespace isoline::compiler::x86_64::testing
