// SPDX-License-Identifier: Apache-2.0
// x86-64's pseudo-instruction bodies as post-allocation steps (#541's E20, x86_64/ExpansionRows.def): each
// expansion against the bytes its C++ emitted before it became steps.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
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
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/testing/ExpansionWalks.hpp>
#include <isoline/compiler/testing/OldModuleBytes.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/compiler/x86_64/ExpansionRows.hpp>
#include <isoline/compiler/x86_64/FrameRows.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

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

/// Each function of @p wat compiled for x86-64 under SystemV in Production mode, its config adjusted by
/// @p adjust: its name (`<variant> f<code index>`) and its bytes as hex, as functionTextsOf() cuts them.
template <typename Adjust>
[[nodiscard]] std::vector<std::pair<std::string, std::string>> variantTextsOf(std::string_view wat,
                                                                              std::string_view variant,
                                                                              Adjust const& adjust)
{
    namespace testing = isoline::execution::testing;
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    auto const module = testing::moduleOf(wat);
    auto config =
        testing::configFor(machine::Architecture::X64, isoline::runtime::ExecutionMode::Production, {});
    config.target.abi = machine::OperatingSystemAbi::SystemV;
    adjust(config);
    auto const code = testing::compileModule(*module, config);
    REQUIRE(code.has_value());
    auto const& compiled = (*code)->compiled();
    auto starts =
        std::vector<uint32_t> { compiled.codeBytes, compiled.trampolineOffset, compiled.trapExitOffset };
    for (auto const offsets: { std::span<uint32_t const> { compiled.functionOffsets },
                               std::span<uint32_t const> { compiled.adapterOffsets },
                               std::span<uint32_t const> { compiled.tailCodeOffsets },
                               std::span<uint32_t const> { compiled.typedEntryOffsets },
                               std::span<uint32_t const> { compiled.hostAdapterOffsets } })
        starts.insert(starts.end(), offsets.begin(), offsets.end());
    if (compiled.constantPoolOffset != 0)
        starts.push_back(compiled.constantPoolOffset);
    std::ranges::sort(starts);
    auto const bytes = std::as_bytes(std::span { compiled.code });
    for (auto const index: std::views::iota(std::size_t { 0 }, compiled.functionOffsets.size()))
    {
        auto const offset = compiled.functionOffsets[index];
        auto const end = *std::ranges::upper_bound(starts, offset);
        texts.emplace_back(std::format("{} f{}", variant, index),
                           isoline::compiler::testing::hexOfBytes(bytes.subspan(offset, end - offset)));
    }
    return texts;
}

/// A module of the control families (#541's L1): branches on a register and on each comparison folded into
/// them (an integer compare, an immediate's, a zero test, an and's test, float orderings, a null test), a
/// branch whose true edge falls through, switches (clamped or branched by the Spectre guard, bounded by the
/// index's range, of shared edges), an unconditional trap, traps on a condition (folded and not, in a loop
/// that stores the countdown first), and a stub's failed status (TrapIfPending).
constexpr auto BranchTrapModule = std::string_view { R"((module
  (memory 1)
  (func (param i32) (result i32) (if (result i32) (local.get 0) (then (i32.const 1)) (else (i32.const 2))))
  (func (param i32 i32) (result i32)
    (if (result i32) (i32.lt_s (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))
  (func (param i64) (result i32)
    (if (result i32) (i64.gt_u (local.get 0) (i64.const 1000)) (then (i32.const 1)) (else (i32.const 2))))
  (func (param i32) (result i32)
    (if (result i32) (i32.and (local.get 0) (i32.const 4)) (then (i32.const 1)) (else (i32.const 2))))
  (func (param f64 f64) (result i32)
    (if (result i32) (f64.lt (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))
  (func (param f32 f32) (result i32)
    (if (result i32) (f32.ge (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))
  (func (param externref) (result i32)
    (if (result i32) (ref.is_null (local.get 0)) (then (i32.const 1)) (else (i32.const 2))))
  (func (param i32) (result i32)
    (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0))
  (func (param i32) (result i32)
    (loop $l (br_if $l (i32.eqz (local.get 0)))) (local.get 0))
  (func (param i32) (result i32)
    (block $c (block $b (block $a (br_table $a $b $c (local.get 0))) (return (i32.const 1)))
      (return (i32.const 2)))
    (i32.const 3))
  (func (param i32) (result i32)
    (block $c (block $b (block $a (br_table $a $b $c (i32.and (local.get 0) (i32.const 1))))
      (return (i32.const 1))) (return (i32.const 2)))
    (i32.const 3))
  (func (param i32) (result i32)
    (block $b (block $a (br_table $a $a $b $a (local.get 0))) (return (i32.const 1)))
    (i32.const 3))
  (func (param i32) (result i32) (if (local.get 0) (then (unreachable))) (local.get 0))
  (func (param i32 i32) (result i32) (i32.div_u (local.get 0) (local.get 1)))
  (func (param i64 i64) (result i64) (i64.div_s (local.get 0) (local.get 1)))
  (func (param externref) (result externref) (ref.as_non_null (local.get 0)))
  (func (param i32 i32) (result i32)
    (loop $l (local.set 0 (i32.div_u (local.get 0) (local.get 1))) (br_if $l (local.get 0)))
    (local.get 0))
  (func (param i32) (result i32) (memory.grow (local.get 0)))
  (func (param i32) (result i32) (memory.fill (i32.const 0) (local.get 0) (local.get 0)) (local.get 0))
))" };

/// A module of the context and poll families (#541's L2): loops whose back edges poll the countdown and the
/// interrupt flag, the countdown alone (a call in the loop polls at its callee's entry), polls of a stored
/// countdown, calls that store the countdown and take it past a leaf callee's entry, a trap that stores it,
/// memory 0's base and bound, and an atomic wait, whose poll charges nothing.
constexpr auto PollModule = std::string_view { R"((module
  (memory 1 1 shared)
  (func $g (param i32) (result i32)
    (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0))
  (func (param i32) (result i32)
    (loop $l (br_if $l (call $g (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))) (local.get 0))
  (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func (param i32) (result i32) (i32.add (call $leaf (local.get 0)) (call $leaf (local.get 0))))
  (func (param i32 i32) (result i32)
    (loop $l (local.set 0 (i32.div_u (local.get 0) (local.get 1))) (br_if $l (local.get 0)))
    (local.get 0))
  (func (param i32) (result i32) (i32.load (local.get 0)))
  (func (param i32) (result i32) (memory.fill (i32.const 0) (local.get 0) (local.get 0)) (local.get 0))
  (func (param i32) (result i32) (memory.atomic.wait32 (local.get 0) (i32.const 0) (i64.const 0)))
  (func (param i32 i32) (result i32)
    (loop $l (local.set 1 (i32.add (local.get 1) (i32.load (local.get 0))))
      (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 4)))))
    (local.get 1))
))" };

/// A module of the bulk memory family (#541's L7): memory.copy within memory 0, within another memory and
/// across two (either way), past an offset span (a minimum of three pages) and of none (a minimum of one
/// page, or of 0), of a dynamic and a constant count; memory.fill of either span; a shared memory's copy
/// (within it and across) and fill.
constexpr auto BulkMemoryModule = std::string_view { R"((module
  (memory $a 3)
  (memory $b 4)
  (memory $z 0)
  (memory $s 3 3 shared)
  (memory $p 1)
  (func (param i32 i32 i32) (memory.copy $a $a (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32) (memory.copy $a $a (local.get 0) (local.get 1) (i32.const 16)))
  (func (param i32 i32 i32) (memory.copy $b $b (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.copy $b $a (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.copy $a $b (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.copy $z $z (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.copy $b $z (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.copy $s $s (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.copy $a $s (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.copy $z $s (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.fill $a (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32) (memory.fill $a (local.get 0) (i32.const 7) (i32.const 16)))
  (func (param i32 i32 i32) (memory.fill $b (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.fill $z (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.fill $s (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.copy $p $p (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32 i32 i32) (memory.fill $p (local.get 0) (local.get 1) (local.get 2)))
))" };

/// Each function of @p wat under every OS ABI and execution mode, then under SystemV in Production mode
/// without the Spectre guard and with the observer polls emitted.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> familyTextsOf(std::string_view wat)
{
    auto texts = isoline::compiler::testing::functionTextsOf(wat, machine::Architecture::X64);
    for (auto& text: variantTextsOf(wat, "unguarded", [](isoline::compiler::CompileConfig& config) {
             config.spectre = isoline::compiler::SpectreGuard::Disabled;
         }))
        texts.push_back(std::move(text));
    for (auto& text: variantTextsOf(wat, "observed", [](isoline::compiler::CompileConfig& config) {
             config.observerPolls = isoline::compiler::ObserverPolls::Emitted;
         }))
        texts.push_back(std::move(text));
    return texts;
}

/// A module of every call an expansion makes (#541's L4): direct, of a callee that pops stack arguments and
/// one that keeps its context; dispatched through a table and a reference, whose host path moves each class
/// of argument, in registers and on the stack, to cells and its results back; imports of every class; stubs;
/// and tail calls through a row, which take the host path from their own frame.
constexpr auto CallModule = std::string_view { R"((module
  (type $one (func (param i32) (result i32)))
  (type $none (func))
  (type $many (func (param i32 i64 f32 f64 v128 funcref i32 i32 i32 i32 i32 i32 f64 f64 f64 f64 f64 f64 f64 v128)
    (result i32 i64 f32 f64 v128 funcref)))
  (type $floats (func (param f32 f64) (result f64)))
  (type $vector (func (param v128) (result v128)))
  (import "h" "one" (func $hostOne (type $one)))
  (import "h" "none" (func $hostNone (type $none)))
  (import "h" "many" (func $hostMany (type $many)))
  (import "h" "floats" (func $hostFloats (type $floats)))
  (import "h" "vector" (func $hostVector (type $vector)))
  (table $t 4 funcref)
  (memory 1)
  (elem (table $t) (i32.const 0) func $leaf $hostOne $many)
  (func $leaf (type $one) (local.get 0))
  (func $many (type $many)
    (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5))
  (func (param i32) (result i32) (call $leaf (local.get 0)))
  (func (type $many)
    (call $many (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5) (local.get 6)
      (local.get 7) (local.get 8) (local.get 9) (local.get 10) (local.get 11) (local.get 12) (local.get 13)
      (local.get 14) (local.get 15) (local.get 16) (local.get 17) (local.get 18) (local.get 19)))
  (func (type $many)
    (call $hostMany (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
      (local.get 6) (local.get 7) (local.get 8) (local.get 9) (local.get 10) (local.get 11) (local.get 12)
      (local.get 13) (local.get 14) (local.get 15) (local.get 16) (local.get 17) (local.get 18) (local.get 19)))
  (func (param i32) (result i32) (call $hostNone) (call $hostOne (local.get 0)))
  (func (param f32 f64) (result f64) (call $hostFloats (local.get 0) (local.get 1)))
  (func (param v128) (result v128) (call $hostVector (local.get 0)))
  (func (param i32) (result i32) (call_indirect $t (type $one) (local.get 0) (local.get 0)))
  (func (param i32 (ref $one)) (result i32) (call_ref $one (local.get 0) (local.get 1)))
  (func (param i32) (result i32) (memory.grow (local.get 0)))
  (func (param i32 i32 i32) (memory.init 0 (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32) (result i32) (return_call $leaf (local.get 0)))
  (func (param i32) (result i32) (return_call $hostOne (local.get 0)))
  (func (param i32) (result i32) (return_call_indirect $t (type $one) (local.get 0) (local.get 0)))
  (data "abc")
))" };

/// Calls inside a try_table (#541's L4): each records its exit and is an exception site, its host path taking
/// Resume.
constexpr auto CatchCallModule = std::string_view { R"((module
  (type $one (func (param i32) (result i32)))
  (import "h" "one" (func $hostOne (type $one)))
  (tag $e (param i32))
  (table $t 2 funcref)
  (elem (table $t) (i32.const 0) func $leaf $hostOne)
  (func $leaf (type $one) (if (local.get 0) (then (throw $e (local.get 0)))) (local.get 0))
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (result i32) (catch $e $h) (call $leaf (local.get 0)))))
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (result i32) (catch $e $h) (call $hostOne (local.get 0)))))
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (result i32) (catch $e $h) (call_indirect $t (type $one) (local.get 0) (local.get 0)))))
  (func (param i32) (result i32) (return_call $hostOne (local.get 0)))
))" };

/// Calls of a module that reloads its instance context after every call (machine::ContextReload::
/// AfterEveryCall, translation::contextReloadOf(): its tail call of an import may leave another instance's
/// context): a direct call of a callee that may return with another reloads it, of one that keeps the
/// caller's not, and a dispatched call reloads it too, through an imported table.
constexpr auto ReloadCallModule = std::string_view { R"((module
  (type $one (func (param i32) (result i32)))
  (import "h" "one" (func $hostOne (type $one)))
  (import "p" "table" (table 2 funcref))
  (memory 1)
  (func $leaf (type $one) (local.get 0))
  (func (param i32) (result i32) (i32.add (call $leaf (local.get 0)) (i32.load (i32.const 8))))
  (func (param i32) (result i32) (call $hostOne (local.get 0)))
  (func (param i32) (result i32) (call_indirect (type $one) (local.get 0) (local.get 0)))
  (func $tail (type $one) (return_call $hostOne (local.get 0)))
  (func (param i32) (result i32) (call $tail (local.get 0)))
))" };

/// Each function of the call modules under each OS ABI and execution mode (#541's L4).
[[nodiscard]] std::vector<std::pair<std::string, std::string>> callTexts()
{
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& [name, wat]: { std::pair { "calls", CallModule },
                                    std::pair { "catch", CatchCallModule },
                                    std::pair { "reload", ReloadCallModule } })
        for (auto& [function, hex]:
             isoline::compiler::testing::functionTextsOf(wat, machine::Architecture::X64))
            texts.emplace_back(std::format("{} {}", name, function), std::move(hex));
    return texts;
}

/// A module of every tail call an expansion makes (#541's L5): to a function of the module whose stack
/// arguments take as many bytes as the caller's (equal), more (growing: the frame link moves down) and fewer
/// (shrinking: it moves up), to the function itself, and with the caller's result area forwarded; through a
/// table and a reference, growing; and to imports of every class, whose host path calls them from the frame
/// not yet left: of stack arguments, of results in the cells and in the forwarded area, of floats and of a
/// v128.
constexpr auto TailCallModule = std::string_view { R"((module
  (type $one (func (param i32) (result i32)))
  (type $wide (func (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (type $narrow (func (param i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (type $single (func (param i64) (result i64)))
  (type $many (func (param i32 i64 f32 f64 v128 funcref i32 i32 i32 i32 i32 i32 f64 f64 f64 f64 f64 f64 f64 v128)
    (result i32 i64 f32 f64 v128 funcref)))
  (type $floats (func (param f32 f64) (result f64)))
  (type $vector (func (param v128) (result v128)))
  (import "h" "one" (func $hostOne (type $one)))
  (import "h" "wide" (func $hostWide (type $wide)))
  (import "h" "many" (func $hostMany (type $many)))
  (import "h" "floats" (func $hostFloats (type $floats)))
  (import "h" "vector" (func $hostVector (type $vector)))
  (table $t 4 funcref)
  (elem (table $t) (i32.const 0) func $leaf $wideLeaf $hostWide $many)
  (func $leaf (type $one) (local.get 0))
  (func $wideLeaf (type $wide) (local.get 11))
  (func $narrowLeaf (type $narrow) (local.get 7))
  (func $many (type $many)
    (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5))
  (func (type $wide)
    (return_call $wideLeaf (local.get 11) (local.get 10) (local.get 9) (local.get 8) (local.get 7) (local.get 6)
      (local.get 5) (local.get 4) (local.get 3) (local.get 2) (local.get 1) (local.get 0)))
  (func (type $single)
    (return_call $wideLeaf (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
      (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)))
  (func (type $wide)
    (return_call $narrowLeaf (local.get 11) (local.get 10) (local.get 9) (local.get 8) (local.get 7) (local.get 6)
      (local.get 5) (local.get 4)))
  (func $self (type $wide)
    (return_call $self (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5) (local.get 6)
      (local.get 7) (local.get 8) (local.get 9) (local.get 10) (local.get 11) (local.get 0)))
  (func (type $one) (return_call $leaf (local.get 0)))
  (func (type $many)
    (return_call $many (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
      (local.get 6) (local.get 7) (local.get 8) (local.get 9) (local.get 10) (local.get 11) (local.get 12)
      (local.get 13) (local.get 14) (local.get 15) (local.get 16) (local.get 17) (local.get 18) (local.get 19)))
  (func (type $one) (return_call $hostOne (local.get 0)))
  (func (type $wide)
    (return_call $hostWide (local.get 11) (local.get 10) (local.get 9) (local.get 8) (local.get 7) (local.get 6)
      (local.get 5) (local.get 4) (local.get 3) (local.get 2) (local.get 1) (local.get 0)))
  (func (type $single)
    (return_call $hostWide (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
      (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)))
  (func (type $many)
    (return_call $hostMany (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
      (local.get 6) (local.get 7) (local.get 8) (local.get 9) (local.get 10) (local.get 11) (local.get 12)
      (local.get 13) (local.get 14) (local.get 15) (local.get 16) (local.get 17) (local.get 18) (local.get 19)))
  (func (type $floats) (return_call $hostFloats (local.get 0) (local.get 1)))
  (func (type $vector) (return_call $hostVector (local.get 0)))
  (func (type $one) (return_call_indirect $t (type $one) (local.get 0) (local.get 0)))
  (func (param i64 i32) (result i64)
    (return_call_indirect $t (type $wide) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
      (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
      (local.get 1)))
  (func (param i64 (ref $wide)) (result i64)
    (return_call_ref $wide (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
      (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 1)))
))" };

/// Tail calls of a module with exception handling (#541's L5): their host paths record the call's site as a
/// Discarded one and take Resume where a host throws; a context callable takes the generic path.
constexpr auto TailCatchModule = std::string_view { R"((module
  (type $one (func (param i32) (result i32)))
  (type $wide (func (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (type $pair (func (param i32) (result i32 i64)))
  (import "h" "one" (func $hostOne (type $one)))
  (import "h" "wide" (func $hostWide (type $wide)))
  (import "h" "pair" (func $hostPair (type $pair)))
  (tag $e (param i32))
  (table $t 2 funcref)
  (elem (table $t) (i32.const 0) func $leaf $hostOne)
  (func $leaf (type $one) (if (local.get 0) (then (throw $e (local.get 0)))) (local.get 0))
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (result i32) (catch $e $h) (call $leaf (local.get 0)))))
  (func (type $one) (return_call $hostOne (local.get 0)))
  (func (type $pair) (return_call $hostPair (local.get 0)))
  (func (param i64) (result i64)
    (return_call $hostWide (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
      (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)))
  (func (type $one) (return_call_indirect $t (type $one) (local.get 0) (local.get 0)))
))" };

/// The FNV-1a hash of @p text.
[[nodiscard]] uint64_t hashOf(std::string_view text) noexcept
{
    auto hash = uint64_t { 0xcbf29ce484222325 };
    for (auto const character: text)
        hash = (hash ^ static_cast<uint8_t>(character)) * uint64_t { 0x100000001b3 };
    return hash;
}

/// What each tail call module compiles to under each OS ABI as a whole (#541's L5): its code's bytes and
/// hash, and its frame descriptions' and unwind records' count and hash, so that the link-only range a
/// resizing tail call's shuffle lies in is held too; then each function under each OS ABI and execution mode.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> tailCallTexts()
{
    using machine::OperatingSystemAbi;
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& [name, wat]:
         { std::pair { "tails", TailCallModule }, std::pair { "tailcatch", TailCatchModule } })
    {
        auto const module = isoline::execution::testing::moduleOf(wat);
        for (auto const& [abi, abiName]: { std::pair { OperatingSystemAbi::SystemV, "SystemV" },
                                           std::pair { OperatingSystemAbi::Windows, "Windows" },
                                           std::pair { OperatingSystemAbi::Apple, "Apple" } })
        {
            auto config = isoline::execution::testing::configFor(
                machine::Architecture::X64, isoline::runtime::ExecutionMode::Production, {});
            config.target.abi = abi;
            auto const code = isoline::execution::testing::compileModule(*module, config);
            REQUIRE(code.has_value());
            auto const& compiled = (*code)->compiled();
            auto frames = std::string {};
            for (auto const& frame: compiled.frames)
                frames += std::format("{} {} {} {} {} {} {} {};",
                                      frame.functionOffset,
                                      frame.functionBytes,
                                      frame.prologueBytes,
                                      frame.firstRecord,
                                      frame.recordCount,
                                      std::to_underlying(frame.signing),
                                      frame.spillOffset,
                                      frame.spillBytes);
            for (auto const& record: compiled.unwindRecords)
                frames += std::format("{} {} {} {} {};",
                                      record.function,
                                      record.prologueOffset,
                                      std::to_underlying(record.operation),
                                      record.registerNumber,
                                      record.size);
            auto const bytes = std::as_bytes(std::span { compiled.code });
            auto const hex = isoline::compiler::testing::hexOfBytes(bytes);
            texts.emplace_back(std::format("{} {} module", name, abiName),
                               std::format("code {} {:016x} frames {} records {} {:016x}",
                                           bytes.size(),
                                           hashOf(hex),
                                           compiled.frames.size(),
                                           compiled.unwindRecords.size(),
                                           hashOf(frames)));
        }
        for (auto& [function, hex]:
             isoline::compiler::testing::functionTextsOf(wat, machine::Architecture::X64))
            texts.emplace_back(std::format("{} {}", name, function), std::move(hex));
    }
    return texts;
}

/// A module of every exception path an expansion makes (#541's L6): throws of every payload type and of more
/// values than the argument registers, throw_ref, try_tables with catch, catch_ref, catch_all and
/// catch_all_ref whose landing pads take values of every type, a throw caught in its own function, one that
/// unwinds through frames which saved registers (many values live across their calls) into a caller's
/// handler, and a host import's call that may unwind into a handler.
constexpr auto ExceptionModule = std::string_view { R"((module
  (type $every (func (param i32 i64 f32 f64 v128 externref)))
  (import "h" "may" (func $host (param i32) (result i32)))
  (tag $none)
  (tag $one (param i32))
  (tag $every (type $every))
  (tag $many (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64))
  (func $throwNone (throw $none))
  (func $throwOne (param i32) (throw $one (local.get 0)))
  (func $throwEvery (type $every)
    (throw $every (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)))
  (func $throwMany (param i64)
    (throw $many (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
      (local.get 0) (local.get 0) (local.get 0) (local.get 0)))
  (func $rethrow (param exnref) (throw_ref (local.get 0)))
  (func $saves (param i64 i64 i64 i64 i64 i64) (result i64)
    (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
    (call $throwOne (i32.wrap_i64 (local.get 0)))
    (i64.add) (i64.add) (i64.add) (i64.add) (i64.add))
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (result i32) (catch $one $h) (throw $one (local.get 0))))
    (i32.const 1) (i32.add))
  (func (result i32 i64 f32 f64 v128 externref)
    (block $h (result i32 i64 f32 f64 v128 externref)
      (try_table (catch $every $h)
        (call $throwEvery (i32.const 1) (i64.const 2) (f32.const 3) (f64.const 4) (v128.const i64x2 5 6)
          (ref.null extern)))
      (unreachable)))
  (func (param i64) (result i64)
    (block $all (result exnref)
      (block $h (result i32 exnref)
        (try_table (catch_ref $one $h) (catch_all_ref $all) (call $throwMany (local.get 0)))
        (return (i64.const 0)))
      (call $rethrow)
      (drop)
      (return (i64.const 1)))
    (call $rethrow)
    (i64.const 2))
  (func (param i64) (result i64)
    (block $h
      (try_table (catch_all $h)
        (drop (call $saves (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)))
        (call $throwNone)))
    (local.get 0))
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (result i32) (catch $one $h) (call $host (local.get 0)))))
))" };

/// A module of the stub calls a row makes (#541's L6): a v128 stub's two calls, a float stub's bits, the
/// GC's allocations and bulk array operations (StubRows.def), and array.copy's CopyElements (a StubCall
/// step).
constexpr auto StubCallModule = std::string_view { R"((module
  (type $s (struct (field i32) (field i64)))
  (type $a (array (mut i32)))
  (data $d "\01\02\03\04\05\06\07\08")
  (func (param v128 v128) (result v128) (i8x16.swizzle (local.get 0) (local.get 1)))
  (func (param f32) (result f32) (f32.ceil (local.get 0)))
  (func (param f64) (result f64) (f64.nearest (local.get 0)))
  (func (param i32 i64) (result (ref $s)) (struct.new $s (local.get 0) (local.get 1)))
  (func (result (ref $s)) (struct.new_default $s))
  (func (param i32) (result (ref $a)) (array.new $a (local.get 0) (local.get 0)))
  (func (param i32) (result (ref $a)) (array.new_fixed $a 3 (local.get 0) (local.get 0) (local.get 0)))
  (func (param i32) (result (ref $a)) (array.new_data $a $d (local.get 0) (local.get 0)))
  (func (param (ref $a) i32) (array.fill $a (local.get 0) (local.get 1) (local.get 1) (local.get 1)))
  (func (param (ref $a) (ref $a) i32)
    (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 2) (local.get 2)))
))" };

/// What each exception and stub call module compiles to under each OS ABI as a whole (#541's L6): its code's
/// bytes and hash, its frame descriptions' and unwind records' count and hash, and its exception sites',
/// handlers', catch clauses', landing pads' and stack maps' count and hash; then each function under each OS
/// ABI and execution mode.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> exceptionTexts()
{
    using machine::OperatingSystemAbi;
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& [name, wat]:
         { std::pair { "exceptions", ExceptionModule }, std::pair { "stubs", StubCallModule } })
    {
        auto const module = isoline::execution::testing::moduleOf(wat);
        for (auto const& [abi, abiName]: { std::pair { OperatingSystemAbi::SystemV, "SystemV" },
                                           std::pair { OperatingSystemAbi::Windows, "Windows" },
                                           std::pair { OperatingSystemAbi::Apple, "Apple" } })
        {
            auto config = isoline::execution::testing::configFor(
                machine::Architecture::X64, isoline::runtime::ExecutionMode::Production, {});
            config.target.abi = abi;
            auto const code = isoline::execution::testing::compileModule(*module, config);
            REQUIRE(code.has_value());
            auto const& compiled = (*code)->compiled();
            auto frames = std::string {};
            for (auto const& frame: compiled.frames)
                frames += std::format("{} {} {} {} {} {} {} {};",
                                      frame.functionOffset,
                                      frame.functionBytes,
                                      frame.prologueBytes,
                                      frame.firstRecord,
                                      frame.recordCount,
                                      std::to_underlying(frame.signing),
                                      frame.spillOffset,
                                      frame.spillBytes);
            for (auto const& record: compiled.unwindRecords)
                frames += std::format("{} {} {} {} {};",
                                      record.function,
                                      record.prologueOffset,
                                      std::to_underlying(record.operation),
                                      record.registerNumber,
                                      record.size);
            auto sites = std::string {};
            for (auto const& site: compiled.exceptionSites)
                sites += std::format("{} {} {} {} {} {} {} {};",
                                     site.returnOffset,
                                     site.codeIndex,
                                     site.labelDepth,
                                     site.innermostHandler,
                                     site.firstLandingPad,
                                     site.landingPadCount,
                                     site.stackMap,
                                     std::to_underlying(site.kind));
            for (auto const& handler: compiled.handlers)
                sites += std::format("h{} {} {} {};",
                                     handler.labelDepth,
                                     handler.parent,
                                     handler.clausesBegin,
                                     handler.clausesCount);
            for (auto const& clause: compiled.catches)
                sites += std::format("c{} {};", std::to_underlying(clause.kind), clause.tag);
            for (auto const pad: compiled.landingPads)
                sites += std::format("p{};", pad);
            for (auto const& entry: compiled.stackMaps)
                sites += std::format(
                    "m{} {} {} {};", entry.codeOffset, entry.firstSlot, entry.slotCount, entry.opaqueCount);
            for (auto const slot: compiled.stackMapSlots)
                sites += std::format("s{};", slot);
            auto const bytes = std::as_bytes(std::span { compiled.code });
            auto const hex = isoline::compiler::testing::hexOfBytes(bytes);
            texts.emplace_back(
                std::format("{} {} module", name, abiName),
                std::format("code {} {:016x} frames {} records {} {:016x} sites {} pads {} {:016x}",
                            bytes.size(),
                            hashOf(hex),
                            compiled.frames.size(),
                            compiled.unwindRecords.size(),
                            hashOf(frames),
                            compiled.exceptionSites.size(),
                            compiled.landingPads.size(),
                            hashOf(sites)));
        }
        for (auto& [function, hex]:
             isoline::compiler::testing::functionTextsOf(wat, machine::Architecture::X64))
            texts.emplace_back(std::format("{} {}", name, function), std::move(hex));
    }
    return texts;
}
} // namespace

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

TEST_CASE("X86_64Expansion.callsEmitTheOldBytes")
{
    // The calls are rows of ExpansionRows.def (#541's L4): a direct call's call of its callee, its return
    // address recorded, the stack arguments its callee popped taken back and r14 reloaded; a dispatched
    // call's row code, its host path deferred, the row's context entered, its call; a stub's entry called,
    // its exit frame recorded first where it may unwind. The host path is a shared body (HostCallBody): the
    // typed leaf adapter's branch, each parameter to its cell, CallHost and the results from their cells.
    // Together they emit what FunctionEmitter::expand(), callDispatched(), afterWasmCall(), callStubEntry()
    // and hostCall() emitted, within whole functions under every OS ABI and execution mode.
    using x64::Pseudo;
    for (auto const pseudo: { Pseudo::CallDirect, Pseudo::CallDispatched, Pseudo::CallStub })
    {
        INFO(std::to_underlying(pseudo));
        REQUIRE(x64::hasExpansionRow(pseudo));
        CHECK(machine::isWellFormedExpansion(x64::expansionRowOf(pseudo).used())
              == machine::ExpansionWellFormedness::Ok);
    }
    // ReloadCallModule reloads its instance context after every call (its tail call of an import makes it):
    // its calls' reloads of r14 are what its entries record.
    auto const bytes = isoline::text::compileText(ReloadCallModule, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const reloading = isoline::compiler::translation::testing::translateOf(*bytes);
    REQUIRE(reloading->module != nullptr);
    CHECK(isoline::compiler::translation::contextReloadOf(*reloading->module)
          == machine::ContextReload::AfterEveryCall);
    constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldCallBytes.inc"
    });
    auto const texts = callTexts();
    REQUIRE(texts.size() == Old.size());
    for (auto const& [old, text]: std::views::zip(Old, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.hex);
    }
}

TEST_CASE("X86_64Expansion.tailCallsEmitTheOldBytes")
{
    // The tail calls' expansions (#541's L5) emit what tailCall(), tailShufflePath(), leaveByJump() and
    // tailHostCallPath() emitted, within whole functions under every OS ABI and execution mode, with every
    // module's frame descriptions: equal, growing and shrinking stack arguments, the function itself, the
    // forwarded result area, dispatched tail calls and their host paths.
    using x64::Pseudo;
    for (auto const pseudo: { Pseudo::TailCallDirect, Pseudo::TailCallDispatched })
    {
        INFO(std::to_underlying(pseudo));
        REQUIRE(x64::hasExpansionRow(pseudo));
        CHECK(machine::isWellFormedExpansion(x64::expansionRowOf(pseudo).used())
              == machine::ExpansionWellFormedness::Ok);
    }
    constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldTailCallBytes.inc"
    });
    auto const texts = tailCallTexts();
    REQUIRE(texts.size() == Old.size());
    for (auto const& [old, text]: std::views::zip(Old, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.hex);
    }
}

TEST_CASE("X86_64Expansion.landingPadsEmitTheOldBytes")
{
    // A throw's exit, the unwound exit's resume sequence and each landing pad's entry (#541's L6), and every
    // stub call a row makes, emit what the C++ emitted, within whole functions under every OS ABI and
    // execution mode, with every module's frame descriptions, exception sites, handlers and stack maps.
    REQUIRE(x64::hasExpansionRow(x64::Pseudo::ThrowExit));
    CHECK(machine::isWellFormedExpansion(x64::expansionRowOf(x64::Pseudo::ThrowExit).used())
          == machine::ExpansionWellFormedness::Ok);
    constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldExceptionBytes.inc"
    });
    auto const texts = exceptionTexts();
    REQUIRE(texts.size() == Old.size());
    for (auto const& [old, text]: std::views::zip(Old, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.hex);
    }
}

TEST_CASE("X86_64Expansion.branchesAndTrapsEmitTheOldBytes")
{
    // The branches, the switch and the traps are rows of ExpansionRows.def, well formed, and the trap sites
    // they branch to a body of steps (TrapSiteBody): together they emit what FunctionEmitter::expand(),
    // switchTable() and trapSite() emitted, within whole functions under every OS ABI and execution mode,
    // without the Spectre guard (a switch's branched bound) and with the observer polls.
    using x64::Pseudo;
    for (auto const pseudo: { Pseudo::Branch,
                              Pseudo::CompareBranch,
                              Pseudo::FloatCompareBranch,
                              Pseudo::Switch,
                              Pseudo::Trap,
                              Pseudo::TrapIf,
                              Pseudo::TrapIfPending })
    {
        INFO(std::to_underlying(pseudo));
        REQUIRE(x64::hasExpansionRow(pseudo));
        CHECK(machine::isWellFormedExpansion(x64::expansionRowOf(pseudo).used())
              == machine::ExpansionWellFormedness::Ok);
    }
    STATIC_CHECK(machine::isWellFormedExpansion(x64::TrapSiteBody) == machine::ExpansionWellFormedness::Ok);
    constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldBranchTrapBytes.inc"
    });
    auto const texts = familyTextsOf(BranchTrapModule);
    REQUIRE(texts.size() == Old.size());
    for (auto const& [old, text]: std::views::zip(Old, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.hex);
    }
}

TEST_CASE("X86_64Expansion.pollsEmitTheOldBytes")
{
    // The polls are rows of ExpansionRows.def, their slow paths out-of-line sections: the borrow undone, the
    // countdown stored, the registers the host call clobbers kept around PollSlow (Float first, each slot
    // aligned), the countdown reloaded and back; they emit what poll() and pollSlowPath() emitted, within
    // whole functions under every OS ABI and execution mode, without the Spectre guard and with the observer
    // polls.
    using x64::Pseudo;
    for (auto const pseudo: { Pseudo::Poll, Pseudo::PollCountdown, Pseudo::PollStored })
    {
        INFO(std::to_underlying(pseudo));
        REQUIRE(x64::hasExpansionRow(pseudo));
        CHECK(machine::isWellFormedExpansion(x64::expansionRowOf(pseudo).used())
              == machine::ExpansionWellFormedness::Ok);
    }
    constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldPollBytes.inc"
    });
    auto const texts = familyTextsOf(PollModule);
    REQUIRE(texts.size() == Old.size());
    for (auto const& [old, text]: std::views::zip(Old, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.hex);
    }
}

TEST_CASE("X86_64Expansion.bulkMemoryEmitsTheOldBytes")
{
    // memory.copy and memory.fill are rows of ExpansionRows.def, their out-of-line paths sections: the range
    // past the offset span checked against the memories' bytes and back into the body, the borrow undone,
    // and the stub's operands stored for the helper the path calls; they emit what copyMemory(),
    // fillMemory() and their slow paths emitted, within whole functions under every OS ABI and execution
    // mode, without the Spectre guard and with the observer polls.
    using x64::Pseudo;
    for (auto const pseudo:
         { Pseudo::CopyMemory, Pseudo::SharedCopyMemory, Pseudo::FillMemory, Pseudo::SharedFillMemory })
    {
        INFO(std::to_underlying(pseudo));
        REQUIRE(x64::hasExpansionRow(pseudo));
        CHECK(machine::isWellFormedExpansion(x64::expansionRowOf(pseudo).used())
              == machine::ExpansionWellFormedness::Ok);
    }
    constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldBulkMemoryBytes.inc"
    });
    auto const texts = familyTextsOf(BulkMemoryModule);
    REQUIRE(texts.size() == Old.size());
    for (auto const& [old, text]: std::views::zip(Old, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.hex);
    }
}

namespace
{

/// The steps of ExpansionRowTable's row @p Row, a source of a compiled walk.
template <std::size_t Row>
struct TableRowSteps
{
    [[nodiscard]] static constexpr std::span<machine::ExpansionStep const> steps() noexcept
    {
        return x64::ExpansionRowTable[Row].used();
    }
};

} // namespace

TEST_CASE("X86_64Expansion.compiledBodiesEmitWhatTheInterpreterDoes")
{
    // Every row, the shared trap site and the frame's sequences compiled at build time (#541's stage 7)
    // emit what the interpreter emits of them, their sections too, under every combination of the facts
    // their steps name (machine/testing/ExpansionWalks.hpp).
    using machine::testing::compiledWalkDifferences;
    auto failing = std::vector<std::size_t> {};
    [&]<std::size_t... Row>(std::index_sequence<Row...>) {
        ((compiledWalkDifferences<TableRowSteps<Row>>() == 0 ? void() : failing.push_back(Row)), ...);
    }(std::make_index_sequence<x64::ExpansionRowTable.size()> {});
    CHECK(failing.empty());
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<x64::TrapSiteBody>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<x64::frameRows::PrologueSequence>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<x64::frameRows::BodyEntrySteps>>() == 0);
    // The rest the lowering compiles (#541's stage 7): the host call's and the host tail call's paths, the
    // landing pad, resume and tail leave sequences and the hardening.
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<x64::HostCallBody>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<x64::HostTailBody>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<x64::frameRows::LandingPadSequence>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<x64::frameRows::ResumeSequence>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<x64::frameRows::TailLeaveSteps>>() == 0);
    auto failingTables = std::vector<std::size_t> {};
    [&]<std::size_t... Row>(std::index_sequence<Row...>) {
        ((compiledWalkDifferences<machine::TableRowSteps<x64::HardeningTable, Row>>() == 0
              ? void()
              : failingTables.push_back(Row)),
         ...);
    }(std::make_index_sequence<x64::HardeningTable.size()> {});
    CHECK(failingTables.empty());
}

TEST_CASE("X86_64Expansion.rowsDeferNoSectionBeforeTheFrame")
{
    // What lies before the frame is the frame's own: finish() places an instruction's sections in the body,
    // or after the exits.
    for (auto const& row: x64::ExpansionRowTable)
        for (auto const& step: row.used())
        {
            INFO(std::to_underlying(row.pseudo));
            CHECK((step.kind != machine::ExpansionStepKind::Defer
                   || step.order != machine::DeferredOrder::Last));
        }
}

TEST_CASE("X86_64Expansion.codeRowsEmitTheirBytes")
{
    // A sequence of bytes a row holds is emitted as it is, of the architecture whose code table it comes
    // from.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = machine::CodeBuffer { memory };
    auto assembler = x64::Assembler { buffer, {}, nullptr };
    struct NoTrait
    {
    };
    auto const trait = NoTrait {};
    auto sink = x64::ExpansionSink { assembler, trait };
    CHECK(sink.architecture() == machine::Architecture::X64);
    constexpr auto Code = std::array { std::byte { 0xF3 }, std::byte { 0x90 }, std::byte { 0xC3 } };
    sink.emitCode(Code);
    CHECK(std::ranges::equal(std::as_bytes(buffer.bytes()), Code));
}
