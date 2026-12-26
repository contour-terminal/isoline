// SPDX-License-Identifier: Apache-2.0
// arm64's pseudo-instruction bodies as post-allocation steps (#541's E21, arm64/ExpansionRows.def): each
// expansion against the bytes its C++ emitted before it became steps.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <iostream>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/ExpansionRows.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ExpansionInterpreter.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/testing/OldModuleBytes.hpp>
#include <isoline/runtime/Trap.hpp>

namespace
{

namespace machine = isoline::compiler::machine;
namespace arm64 = isoline::compiler::arm64;

/// One recorded expansion: what it is, and its bytes as hex.
struct OldBytes
{
    std::string_view name; ///< Its function, OS ABI and execution mode.
    std::string_view hex;  ///< Its bytes.
};

/// A module whose functions trap naming their subject: call_indirect past its table's end (TrapIfSubject,
/// UndefinedElement) and through a null slot (TrapIfZeroSubject, UninitializedElement), of an i32 index and
/// of an i64 one, and in a loop after its poll, where a trap site stores the step countdown.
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

/// One subject trap expanded alone: its pseudo, its condition or tested register, code, subject and, where it
/// stores one, countdown.
struct TrapSubjectCase
{
    std::string_view name;                           ///< How the record names it.
    arm64::Pseudo pseudo;                            ///< TrapIfSubject or TrapIfZeroSubject.
    machine::MachineOperand tested;                  ///< b.cond's condition, or cbz's register.
    isoline::runtime::TrapCode code;                 ///< Its trap.
    arm64::GeneralRegister subject;                  ///< The subject's register.
    std::optional<arm64::GeneralRegister> countdown; ///< The countdown's register, where the site stores it.
};

/// A register operand of @p reg, as the register allocator leaves a Use.
[[nodiscard]] machine::MachineOperand allocated(arm64::GeneralRegister reg)
{
    return machine::RegisterOperand { .name = machine::RegisterName::of(arm64::physical(reg)),
                                      .role = machine::OperandRole::Use };
}

/// The bytes of each subject trap expanded alone through a FunctionLowering, its site after the body
/// (finish()), the trap exit bound past them: its name and its bytes.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> trapSubjectUnitTexts()
{
    using arm64::GeneralRegister;
    using isoline::runtime::TrapCode;
    auto const condition = machine::MachineOperand { machine::Immediate {
        .value = std::to_underlying(arm64::ConditionCode::CarrySet) } };
    auto const cases = std::to_array<TrapSubjectCase>({
        { .name = "TrapIfSubject hs UndefinedElement x3",
          .pseudo = arm64::Pseudo::TrapIfSubject,
          .tested = condition,
          .code = TrapCode::UndefinedElement,
          .subject = GeneralRegister::X3,
          .countdown = std::nullopt },
        { .name = "TrapIfSubject hs UndefinedElement x5 countdown x9",
          .pseudo = arm64::Pseudo::TrapIfSubject,
          .tested = condition,
          .code = TrapCode::UndefinedElement,
          .subject = GeneralRegister::X5,
          .countdown = GeneralRegister::X9 },
        { .name = "TrapIfZeroSubject x2 UninitializedElement x4",
          .pseudo = arm64::Pseudo::TrapIfZeroSubject,
          .tested = allocated(GeneralRegister::X2),
          .code = TrapCode::UninitializedElement,
          .subject = GeneralRegister::X4,
          .countdown = std::nullopt },
        { .name = "TrapIfZeroSubject x6 UninitializedElement x7 countdown x15",
          .pseudo = arm64::Pseudo::TrapIfZeroSubject,
          .tested = allocated(GeneralRegister::X6),
          .code = TrapCode::UninitializedElement,
          .subject = GeneralRegister::X7,
          .countdown = GeneralRegister::X15 },
    });
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& trapCase: cases)
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = machine::MachineFunction { memory };
        auto const block = function.createBlock(machine::Hotness::Normal);
        auto operands = std::vector<machine::MachineOperand> {
            trapCase.tested,
            machine::Immediate { .value = std::to_underlying(trapCase.code) },
            allocated(trapCase.subject),
        };
        if (trapCase.countdown)
            operands.push_back(allocated(*trapCase.countdown));
        auto const instruction = function.append(block, arm64::opcodeOf(trapCase.pseudo), operands);
        auto buffer = machine::CodeBuffer { memory };
        auto const blockLabels = std::vector<machine::CodeLabel> { buffer.createLabel() };
        auto const functions = std::vector<machine::CodeLabel> {};
        auto const labels =
            machine::ModuleLabels { .functions = functions, .trapExit = buffer.createLabel() };
        auto const frame = machine::FrameLayout { .totalBytes = 16 };
        auto lowering = arm64::FunctionLowering {
            function, frame, labels, arm64::hardeningFor(machine::OperatingSystemAbi::SystemV), memory
        };
        auto assembler = arm64::BufferAssembler { buffer, blockLabels, memory };
        lowering.beginBody();
        lowering.expand(assembler, instruction, trapCase.pseudo, function.operands(instruction));
        lowering.finish(assembler);
        buffer.bind(labels.trapExit);
        REQUIRE(buffer.resolve().has_value());
        texts.emplace_back(std::format("unit {}", trapCase.name),
                           isoline::compiler::testing::hexOfBytes(std::as_bytes(buffer.bytes())));
    }
    return texts;
}

/// Every trap site the record covers: each expanded alone, then each function of TrapSiteModule under each OS
/// ABI and execution mode.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> trapSubjectTexts()
{
    auto texts = trapSubjectUnitTexts();
    for (auto& text:
         isoline::compiler::testing::functionTextsOf(TrapSiteModule, machine::Architecture::Arm64))
        texts.push_back(std::move(text));
    return texts;
}

} // namespace

TEST_CASE("Arm64Expansion.captureOldTrapSiteBytes", "[.capture]")
{
    for (auto const& [name, hex]: trapSubjectTexts())
        std::cout << std::format("    {{ \"{}\", \"{}\" }},\n", name, hex);
}

TEST_CASE("Arm64Expansion.trapSubjectEmitsTheOldBytes")
{
    // Both subject traps are rows of ExpansionRows.def, well formed, their sites out-of-line sections with
    // the body's paths, and emit what FunctionLowering::expand() and trapSite() emitted, within whole
    // functions under every OS ABI and execution mode.
    for (auto const pseudo: { arm64::Pseudo::TrapIfSubject, arm64::Pseudo::TrapIfZeroSubject })
    {
        CHECK(arm64::hasExpansionRow(pseudo));
        CHECK(machine::isWellFormedExpansion(arm64::expansionRowOf(pseudo).used())
              == machine::ExpansionWellFormedness::Ok);
        CHECK(machine::deferredSectionOf(arm64::expansionRowOf(pseudo).used(), 0).size() == 6);
    }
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

TEST_CASE("Arm64Expansion.pendingWordsAreTwoHalfwords")
{
    // A subject trap's pending word is written by movz of its low halfword and movk of its high one, as
    // expandConstant() synthesized it before the row did: for every code a trap may name, none of its words
    // is a logical immediate or a movn, or a single halfword.
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const code:
         std::views::iota(uint8_t { 1 }, uint8_t { std::to_underlying(isoline::runtime::LastTrapCode) + 1 }))
    {
        INFO("code " << int { code });
        auto const word = machine::pendingTrapWord(static_cast<isoline::runtime::TrapCode>(code),
                                                   isoline::compiler::SubjectPresence::Present);
        auto const steps = arm64::synthesizeConstant(word, arm64::OperandWidth::W32, memory);
        REQUIRE(steps.size() == 2);
        CHECK(steps[0].operation == arm64::SynthesisOperation::Movz);
        CHECK(steps[0].halfword == (word & 0xFFFFU));
        CHECK(steps[0].shift == 0);
        CHECK(steps[1].operation == arm64::SynthesisOperation::Movk);
        CHECK(steps[1].halfword == (word >> 16U));
        CHECK(steps[1].shift == 16);
    }
}
