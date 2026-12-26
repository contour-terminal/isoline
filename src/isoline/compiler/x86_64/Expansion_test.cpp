// SPDX-License-Identifier: Apache-2.0
// x86-64's pseudo-instruction bodies as post-allocation steps (#541's E20, x86_64/ExpansionRows.def): each
// expansion against the bytes its C++ emitted before it became steps.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/testing/OldModuleBytes.hpp>
#include <isoline/compiler/x86_64/ExpansionRows.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/runtime/Trap.hpp>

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

/// A module whose functions trap naming their subject (Pseudo::TrapIfSubject): call_indirect past its table's
/// end (UndefinedElement) and through a null slot (UninitializedElement), of an i32 index and of an i64 one,
/// and in a loop after its poll, where a trap site may store the step countdown.
constexpr auto TrapSiteModule = std::string_view { R"((module
  (type $f (func (param i32) (result i32)))
  (table $t 4 funcref)
  (table $u i64 4 funcref)
  (func $id (param i32) (result i32) (local.get 0))
  (elem (table $t) (i32.const 0) func $id)
  (func (param i32) (result i32) (call_indirect $t (type $f) (local.get 0) (local.get 0)))
  (func (param i64) (result i32) (call_indirect $u (type $f) (i32.const 1) (local.get 0)))
  (func (param i32 i32) (result i32) (local $s i32)
    (loop $again
      (local.set $s (i32.add (local.get $s) (call_indirect $t (type $f) (local.get 1) (local.get 0))))
      (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (local.get $s))
))" };

/// One trap site expanded alone: its condition, code, subject and, where it stores one, countdown.
struct TrapSubjectCase
{
    std::string_view name;           ///< How the record names it.
    x64::ConditionCode condition;    ///< Its jcc's condition.
    isoline::runtime::TrapCode code; ///< Its trap.
    Gpr subject;                     ///< The subject's register.
    std::optional<Gpr> countdown;    ///< The countdown's register, where the site stores it first.
};

/// The bytes of each TrapIfSubject expanded alone through a FunctionEmitter, its site after the body
/// (finish()), the trap exit bound past them: its name and its bytes.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> trapSubjectUnitTexts()
{
    using isoline::runtime::TrapCode;
    auto const cases = std::to_array<TrapSubjectCase>({
        { .name = "ae UndefinedElement rcx",
          .condition = x64::ConditionCode::AboveOrEqual,
          .code = TrapCode::UndefinedElement,
          .subject = Gpr::Rcx,
          .countdown = std::nullopt },
        { .name = "e UninitializedElement r9",
          .condition = x64::ConditionCode::Equal,
          .code = TrapCode::UninitializedElement,
          .subject = Gpr::R9,
          .countdown = std::nullopt },
        { .name = "ae UndefinedElement rdx countdown rbx",
          .condition = x64::ConditionCode::AboveOrEqual,
          .code = TrapCode::UndefinedElement,
          .subject = Gpr::Rdx,
          .countdown = Gpr::Rbx },
        { .name = "e UninitializedElement r11 countdown r13",
          .condition = x64::ConditionCode::Equal,
          .code = TrapCode::UninitializedElement,
          .subject = Gpr::R11,
          .countdown = Gpr::R13 },
    });
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& trapCase: cases)
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = machine::MachineFunction { memory };
        auto const block = function.createBlock(machine::Hotness::Normal);
        auto operands = std::vector<MachineOperand> {
            machine::Immediate { .value = std::to_underlying(trapCase.condition) },
            machine::Immediate { .value = std::to_underlying(trapCase.code) },
            allocated(trapCase.subject, OperandRole::Use),
        };
        if (trapCase.countdown)
            operands.push_back(allocated(*trapCase.countdown, OperandRole::Use));
        auto const instruction = function.append(block, x64::opcodeOf(x64::Pseudo::TrapIfSubject), operands);
        auto buffer = machine::CodeBuffer { memory };
        auto const blockLabels = std::vector<machine::CodeLabel> { buffer.createLabel() };
        auto const functions = std::vector<machine::CodeLabel> {};
        auto const labels =
            machine::ModuleLabels { .functions = functions, .trapExit = buffer.createLabel() };
        auto assembler = x64::Assembler { buffer, blockLabels, nullptr };
        auto const frame = machine::FrameLayout { .totalBytes = 16 };
        auto const conventions = x64::CallConventions { .internal = x64::WasmInternalConvention,
                                                        .host = x64::SystemVConvention,
                                                        .floats = x64::AllocatableFloat };
        auto emitter = x64::FunctionEmitter { assembler, function, frame, conventions, labels, memory };
        emitter.expand(instruction, std::nullopt, x64::ConditionFlags::Unknown);
        auto const cancellation = isoline::compiler::CompileCancellation {};
        auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
        auto poll = isoline::compiler::CancellationPoll { interruption };
        REQUIRE(emitter.finish(poll).has_value());
        buffer.bind(labels.trapExit);
        REQUIRE_FALSE(assembler.failure().has_value());
        REQUIRE(buffer.resolve().has_value());
        texts.emplace_back(std::format("unit {}", trapCase.name), hexOf(buffer.bytes()));
    }
    return texts;
}

/// Every trap site the record covers: each expanded alone, then each function of TrapSiteModule under each OS
/// ABI and execution mode.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> trapSubjectTexts()
{
    auto texts = trapSubjectUnitTexts();
    for (auto& text: isoline::compiler::testing::functionTextsOf(TrapSiteModule, machine::Architecture::X64))
        texts.push_back(std::move(text));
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

TEST_CASE("X86_64Expansion.captureOldTrapSiteBytes", "[.capture]")
{
    for (auto const& [name, hex]: trapSubjectTexts())
        std::cout << std::format("    {{ \"{}\", \"{}\" }},\n", name, hex);
}

TEST_CASE("X86_64Expansion.trapSubjectEmitsTheOldBytes")
{
    // The subject trap is its row of ExpansionRows.def, well formed, its site an out-of-line section with the
    // body's paths, and emits what FunctionEmitter::expand() and trapSite() emitted: alone, with and without
    // a countdown to store, and within whole functions under every OS ABI and execution mode.
    STATIC_CHECK(x64::hasExpansionRow(x64::Pseudo::TrapIfSubject));
    STATIC_CHECK(machine::isWellFormedExpansion(x64::expansionRowOf(x64::Pseudo::TrapIfSubject).used())
                 == machine::ExpansionWellFormedness::Ok);
    STATIC_CHECK(machine::deferredSectionOf(x64::expansionRowOf(x64::Pseudo::TrapIfSubject).used(), 0).size()
                 == 4);
    constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldTrapSiteBytes.inc"
    });
    auto const texts = trapSubjectTexts();
    REQUIRE(texts.size() == Old.size());
    for (auto const& [old, text]: std::views::zip(Old, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.hex);
    }
}
