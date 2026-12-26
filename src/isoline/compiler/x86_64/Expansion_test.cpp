// SPDX-License-Identifier: Apache-2.0
// x86-64's pseudo-instruction bodies as post-allocation steps (#541's E20, x86_64/ExpansionRows.def): each
// expansion against the bytes its C++ emitted before it became steps.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory_resource>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/x86_64/ExpansionRows.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>

namespace
{

namespace machine = isoline::compiler::machine;
namespace x64 = isoline::compiler::x86_64;
using isoline::binary::AtomicOperation;
using machine::MachineOperand;
using machine::OperandRole;
using x64::Gpr;

/// One recorded expansion: what it is, and its bytes as hex.
struct OldBytes
{
    std::string_view name; ///< The pseudo, its operation, width and assignment.
    std::string_view hex;  ///< Its bytes.
};

/// A register operand of @p reg in @p role, as the register allocator leaves an operand of that constraint.
[[nodiscard]] MachineOperand allocated(Gpr reg, OperandRole role)
{
    return machine::RegisterOperand { .name = machine::RegisterName::of(x64::physical(reg)), .role = role };
}

/// The hex text of @p bytes.
[[nodiscard]] std::string hexOf(std::span<uint8_t const> bytes)
{
    auto text = std::string {};
    for (auto const byte: bytes)
        text += std::format("{:02x}", byte);
    return text;
}

/// One register assignment of an atomic loop: its access, operand, old value (rax, cmpxchg's) and scratch.
struct LoopAssignment
{
    std::string_view name; ///< How the record names it.
    MachineOperand access; ///< The memory operand.
    Gpr value;             ///< The operand.
    Gpr scratch;           ///< The scratch register the operation computes into.
};

/// The assignments the record covers: plain registers, and REX-extended ones with a faulting indexed access.
[[nodiscard]] std::vector<LoopAssignment> loopAssignments()
{
    return {
        { .name = "rcx rdx [rbx]", .access = x64::at(Gpr::Rbx), .value = Gpr::Rcx, .scratch = Gpr::Rdx },
        { .name = "r9 r11 [r12+r13+16] faulting",
          .access = machine::MemoryOperand { .base = machine::RegisterName::of(x64::physical(Gpr::R12)),
                                             .index = machine::RegisterName::of(x64::physical(Gpr::R13)),
                                             .faultMode = isoline::compiler::FaultMode::MayFault,
                                             .displacement = 16 },
          .value = Gpr::R9,
          .scratch = Gpr::R11 },
    };
}

/// Each atomic loop the record covers, by assignment, then width (1, 2, 4, 8), then and, or and xor: its name
/// and its bytes, expanded alone.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> atomicLoopTexts()
{
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& assignment: loopAssignments())
        for (auto const bytes: { 1, 2, 4, 8 })
            for (auto const& [operation, name]: std::to_array<std::pair<AtomicOperation, std::string_view>>(
                     { { AtomicOperation::And, "and" },
                       { AtomicOperation::Or, "or" },
                       { AtomicOperation::Xor, "xor" } }))
            {
                auto memory = std::pmr::monotonic_buffer_resource {};
                auto buffer = machine::CodeBuffer { memory };
                auto assembler = x64::Assembler { buffer, {}, nullptr };
                auto const operands = std::to_array<MachineOperand>({
                    machine::Immediate { .value = std::to_underlying(operation) },
                    machine::Immediate { .value = bytes },
                    assignment.access,
                    allocated(assignment.value, OperandRole::Use),
                    allocated(Gpr::Rax, OperandRole::UseDef),
                    allocated(assignment.scratch, OperandRole::Early),
                });
                x64::expandAtomicLoop(assembler, operands);
                REQUIRE_FALSE(assembler.failure().has_value());
                REQUIRE(buffer.resolve().has_value());
                texts.emplace_back(std::format("{} {} {}", name, bytes, assignment.name),
                                   hexOf(buffer.bytes()));
            }
    return texts;
}

} // namespace

TEST_CASE("X86_64Expansion.captureOldAtomicLoopBytes", "[.capture]")
{
    for (auto const& [name, hex]: atomicLoopTexts())
        std::cout << std::format("    {{ \"{}\", \"{}\" }},\n", name, hex);
}

TEST_CASE("X86_64Expansion.atomicLoopBodyEmitsTheOldBytes")
{
    // The loop is its row of ExpansionRows.def, well formed, and emits what atomicLoop() emitted.
    STATIC_CHECK(machine::isWellFormedExpansion(x64::expansionRowOf(x64::Pseudo::AtomicLoop).used())
                 == machine::ExpansionWellFormedness::Ok);
    constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldAtomicLoopBytes.inc"
    });
    auto const texts = atomicLoopTexts();
    REQUIRE(texts.size() == Old.size());
    for (auto const& [old, text]: std::views::zip(Old, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.hex);
    }
}
