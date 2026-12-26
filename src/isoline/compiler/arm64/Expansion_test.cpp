// SPDX-License-Identifier: Apache-2.0
// arm64's pseudo-instruction bodies as post-allocation steps (#541's E21, arm64/ExpansionRows.def): each
// expansion against the bytes its C++ emitted before it became steps.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <iterator>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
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

/// A module whose functions branch and trap every way the selection emits (#541's L1): on a register, a bit
/// (tbz and tbnz, under a wrap and a zero test), a zero test (cbz and cbnz, W and X), a comparison and a
/// float ordering; trap (unreachable), trap_if of a register and of a folded comparison, a division's zero
/// test (W and X) and its overflow, the same in a loop after its poll, where a trap site stores the step
/// countdown, a switch, a call_indirect's checks, ref.as_non_null, a truncation's range, and a stub's failed
/// status.
constexpr auto BranchTrapModule = std::string_view { R"((module
  (type $f (func (param i32) (result i32)))
  (table $t 2 funcref)
  (memory 1)
  (func $id (param i32) (result i32) (local.get 0))
  (elem (table $t) (i32.const 0) func $id)
  (func (param i32) (result i32)
    (if (i32.and (local.get 0) (i32.const 8)) (then (return (i32.const 1))))
    (if (i32.eqz (i32.and (local.get 0) (i32.const 4))) (then (return (i32.const 2))))
    (if (i32.eqz (local.get 0)) (then (return (i32.const 3))))
    (if (i32.lt_s (local.get 0) (i32.const 10)) (then (return (i32.const 4))))
    (if (result i32) (local.get 0) (then (i32.const 5)) (else (i32.const 6))))
  (func (param i64) (result i32)
    (if (i32.wrap_i64 (i64.and (local.get 0) (i64.const 16))) (then (return (i32.const 1))))
    (if (i64.eq (i64.and (local.get 0) (i64.const 0x100000000)) (i64.const 0)) (then (return (i32.const 2))))
    (if (i64.ne (local.get 0) (i64.const 0)) (then (return (i32.const 3))))
    (if (i64.gt_u (local.get 0) (i64.const 99)) (then (return (i32.const 4))))
    (i32.const 0))
  (func (param f64 f64 f32) (result i32)
    (if (f64.lt (local.get 0) (local.get 1)) (then (return (i32.const 1))))
    (if (f32.eq (local.get 2) (f32.const 1)) (then (return (i32.const 2))))
    (i32.const 0))
  (func (param i32) (result i32) (if (local.get 0) (then unreachable)) (i32.const 1))
  (func (param i32 i32) (result i32) (i32.div_u (local.get 0) (local.get 1)))
  (func (param i64 i64) (result i64) (i64.div_s (local.get 0) (local.get 1)))
  (func (param i32 i32) (result i32) (local $s i32)
    (loop $again
      (local.set $s (i32.add (local.get $s) (i32.div_u (local.get 1) (local.get 0))))
      (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (local.get $s))
  (func (param i32) (result i32)
    (block $c (block $b (block $a (br_table $a $b $c (local.get 0))) (return (i32.const 1)))
      (return (i32.const 2)))
    (i32.const 3))
  (func (param i32) (result i32) (call_indirect $t (type $f) (local.get 0) (local.get 0)))
  (func (param funcref) (result funcref) (ref.as_non_null (local.get 0)))
  (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))
  (func (param i32 i32) (memory.fill (local.get 0) (i32.const 0) (local.get 1)))
  (func (param i32) (result i32) (memory.grow (local.get 0)))
))" };

/// An assembler that prints each call made of it, one line each, its labels numbered by their first
/// appearance: what an expansion asked of the assembler, short branches and far ones apart.
class RecordingAssembler final: public arm64::IAssembler
{
  public:
    void emit(arm64::Mnemonic mnemonic, std::span<machine::MachineOperand const> operands) override
    {
        line(std::format("{}{}", arm64::encodingRow(mnemonic).name, operandsText(operands)));
    }

    void emitCode(std::span<std::byte const> code) override
    {
        line(std::format("code {}", isoline::compiler::testing::hexOfBytes(code)));
    }

    void branchTo(arm64::Mnemonic mnemonic,
                  std::span<machine::MachineOperand const> operands,
                  arm64::LocalLabel target) override
    {
        line(std::format(
            "{}{} -> {}", arm64::encodingRow(mnemonic).name, operandsText(operands), name(target)));
    }

    void farBranchTo(arm64::Mnemonic mnemonic,
                     std::span<machine::MachineOperand const> operands,
                     arm64::LocalLabel target) override
    {
        line(std::format(
            "far {}{} -> {}", arm64::encodingRow(mnemonic).name, operandsText(operands), name(target)));
    }

    // Past the module labels' numbers (a trap exit's CodeLabel stands in for a LocalLabel).
    [[nodiscard]] arm64::LocalLabel label() override { return arm64::LocalLabel { 1'000 + _labels++ }; }

    void bind(arm64::LocalLabel label) override { line(std::format("{}:", name(label))); }

    void bindBlock(machine::BlockId block) override
    {
        line(std::format("block {}:", std::to_underlying(block)));
    }

    [[nodiscard]] uint64_t offset() const noexcept override { return _lines * 4; }

    void tableEntryTo(machine::BlockId block, arm64::LocalLabel anchor) override
    {
        // A run of entries is one line, its count and an FNV-1a hash of its blocks and anchors.
        constexpr auto Prime = uint64_t { 0x100'0000'01B3 };
        for (auto const value:
             { uint64_t { std::to_underlying(block) }, uint64_t { std::to_underlying(anchor) } })
            _entryHash = (_entryHash ^ value) * Prime;
        ++_entries;
    }

    void recordFrame(isoline::compiler::ReturnAddressSigning /*signing*/) override { line("frame"); }

    void recordUnwind(isoline::compiler::UnwindOperation /*operation*/,
                      uint8_t registerNumber,
                      uint32_t size) override
    {
        line(std::format("unwind {} {}", registerNumber, size));
    }

    void recordReturnAddress(uint32_t instruction) override { line(std::format("return {}", instruction)); }

    /// @return Every line so far.
    [[nodiscard]] std::string const& text()
    {
        flushEntries();
        return _text;
    }

  private:
    static constexpr auto EntryHashBasis = uint64_t { 0xCBF2'9CE4'8422'2325 };

    void flushEntries()
    {
        if (_entries == 0)
            return;
        _text += std::format("{} entries {:016x}; ", _entries, _entryHash);
        _lines += _entries;
        _entries = 0;
        _entryHash = EntryHashBasis;
    }

    void line(std::string_view text)
    {
        flushEntries();
        _text += text;
        _text += "; ";
        ++_lines;
    }

    /// The name of @p label: L and its index among the labels in order of first appearance.
    [[nodiscard]] std::string name(arm64::LocalLabel label)
    {
        auto const found = std::ranges::find(_seen, label);
        if (found != _seen.end())
            return std::format("L{}", std::distance(_seen.begin(), found));
        _seen.push_back(label);
        return std::format("L{}", _seen.size() - 1);
    }

    [[nodiscard]] static std::string registerText(machine::RegisterName const& reg)
    {
        if (reg.kind == machine::RegisterKind::None)
            return "-";
        return std::format(
            "{}{}", reg.registerClass == machine::RegisterClass::General ? "x" : "v", reg.number);
    }

    [[nodiscard]] static std::string operandsText(std::span<machine::MachineOperand const> operands)
    {
        auto text = std::string {};
        for (auto const& operand: operands)
        {
            text += ' ';
            if (auto const* reg = std::get_if<machine::RegisterOperand>(&operand))
                text += registerText(reg->name);
            else if (auto const* value = std::get_if<machine::Immediate>(&operand))
                text += std::format("#{}", value->value);
            else if (auto const* memory = std::get_if<machine::MemoryOperand>(&operand))
                text += std::format("[{},{},{},{},{},{}]",
                                    registerText(memory->base),
                                    registerText(memory->index),
                                    memory->scale,
                                    std::to_underlying(memory->extension),
                                    registerText(memory->countdown),
                                    memory->displacement);
            else if (auto const* target = std::get_if<machine::LabelOperand>(&operand))
                text += std::format("block{}", std::to_underlying(target->block));
            else
                text += "?";
        }
        return text;
    }

    std::string _text;
    std::size_t _lines = 0;
    uint32_t _labels = 0;
    std::size_t _entries = 0;
    uint64_t _entryHash = EntryHashBasis;
    std::vector<arm64::LocalLabel> _seen;
};

/// One branch, switch or trap pseudo expanded alone (#541's L1): its name, pseudo and operands; a switch's
/// labels name blocks 1 and 2 past the block it ends.
struct ControlUnitCase
{
    std::string name;                              ///< How the record names it.
    arm64::Pseudo pseudo;                          ///< The pseudo.
    std::vector<machine::MachineOperand> operands; ///< Its operands, allocated.
};

/// A switch of @p count targets past its fallback, its barrier @p barrier, its index in x3: the fallback and
/// the targets name blocks 1 and 2 by turns.
[[nodiscard]] ControlUnitCase switchCase(uint32_t count, isoline::compiler::SpeculationBarrier barrier)
{
    auto operands = std::vector<machine::MachineOperand> {
        allocated(arm64::GeneralRegister::X3),
        machine::Immediate { .value = count },
        machine::Immediate { .value = std::to_underlying(barrier) },
    };
    for (auto const target: std::views::iota(uint32_t { 0 }, count + 1))
        operands.emplace_back(machine::LabelOperand { .block = machine::BlockId { 1 + (target % 2) } });
    return { .name = std::format("Switch {} barrier {}", count, std::to_underlying(barrier)),
             .pseudo = arm64::Pseudo::Switch,
             .operands = std::move(operands) };
}

/// The assembler calls of each branch, switch and trap pseudo expanded alone through a FunctionLowering, its
/// trap site, pending exit and paths after the body (finish()): its name and its calls.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> controlUnitTexts()
{
    using arm64::GeneralRegister;
    using isoline::compiler::SpeculationBarrier;
    using isoline::runtime::TrapCode;
    auto const imm = [](int64_t value) {
        return machine::MachineOperand { machine::Immediate { .value = value } };
    };
    auto const code = [&](TrapCode trap) {
        return imm(std::to_underlying(trap));
    };
    auto const condition = imm(std::to_underlying(arm64::ConditionCode::Higher));
    auto const w32 = imm(std::to_underlying(arm64::OperandWidth::W32));
    auto const x64 = imm(std::to_underlying(arm64::OperandWidth::X64));
    auto cases = std::vector<ControlUnitCase> {
        { "Trap Unreachable", arm64::Pseudo::Trap, { code(TrapCode::Unreachable) } },
        { "Trap Unreachable countdown x9",
          arm64::Pseudo::Trap,
          { code(TrapCode::Unreachable), allocated(GeneralRegister::X9) } },
        { "TrapIf hi IntegerOverflow",
          arm64::Pseudo::TrapIf,
          { condition, code(TrapCode::IntegerOverflow) } },
        { "TrapIf hi IntegerOverflow countdown x15",
          arm64::Pseudo::TrapIf,
          { condition, code(TrapCode::IntegerOverflow), allocated(GeneralRegister::X15) } },
        { "TrapIfZero x2 W32 IntegerDivideByZero",
          arm64::Pseudo::TrapIfZero,
          { allocated(GeneralRegister::X2), code(TrapCode::IntegerDivideByZero), w32 } },
        { "TrapIfZero x4 X64 IntegerDivideByZero countdown x7",
          arm64::Pseudo::TrapIfZero,
          { allocated(GeneralRegister::X4),
            code(TrapCode::IntegerDivideByZero),
            x64,
            allocated(GeneralRegister::X7) } },
        { "TrapIfPending x0", arm64::Pseudo::TrapIfPending, { allocated(GeneralRegister::X0) } },
    };
    for (auto const count: { 1U, 3U, 65'535U, 65'536U, 70'000U, 0x1'2345U })
        for (auto const barrier: { SpeculationBarrier::None, SpeculationBarrier::AfterClamp })
            cases.push_back(switchCase(count, barrier));
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& unit: cases)
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = machine::MachineFunction { memory };
        auto const block = function.createBlock(machine::Hotness::Normal);
        std::ignore = function.createBlock(machine::Hotness::Normal);
        std::ignore = function.createBlock(machine::Hotness::Normal);
        auto const instruction = function.append(block, arm64::opcodeOf(unit.pseudo), unit.operands);
        auto buffer = machine::CodeBuffer { memory };
        auto const functions = std::vector<machine::CodeLabel> {};
        auto const labels =
            machine::ModuleLabels { .functions = functions, .trapExit = buffer.createLabel() };
        auto const frame = machine::FrameLayout { .totalBytes = 16 };
        auto lowering = arm64::FunctionLowering {
            function, frame, labels, arm64::hardeningFor(machine::OperatingSystemAbi::SystemV), memory
        };
        auto assembler = RecordingAssembler {};
        lowering.beginBody();
        lowering.expand(assembler, instruction, unit.pseudo, function.operands(instruction));
        lowering.finish(assembler);
        texts.emplace_back(std::format("unit {}", unit.name), assembler.text());
    }
    return texts;
}

/// Every branch and trap the record covers: each pseudo expanded alone, then each function of
/// BranchTrapModule under each OS ABI and execution mode.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> branchTrapTexts()
{
    auto texts = controlUnitTexts();
    for (auto& text:
         isoline::compiler::testing::functionTextsOf(BranchTrapModule, machine::Architecture::Arm64))
        texts.push_back(std::move(text));
    return texts;
}

} // namespace

TEST_CASE("Arm64Expansion.captureOldTrapSiteBytes", "[.capture]")
{
    for (auto const& [name, hex]: trapSubjectTexts())
        std::cout << std::format("    {{ \"{}\", \"{}\" }},\n", name, hex);
}

TEST_CASE("Arm64Expansion.captureOldBranchTrapBytes", "[.capture]")
{
    for (auto const& [name, text]: branchTrapTexts())
        std::cout << std::format("    {{ \"{}\", \"{}\" }},\n", name, text);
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

TEST_CASE("Arm64Expansion.branchesAndTrapsEmitTheOldBytes")
{
    // A trap, a trap on a condition or a zero test (to the shared trap site of its code, a far branch where
    // the branch relaxes), a stub's failed status (to the pending exit) and a switch (its count, clamp,
    // barrier and jump) are rows of ExpansionRows.def, and the shared trap site a body of steps of its own
    // (TrapSiteBody), emitting what FunctionLowering::expand(), trapSite() and switchTable() did, alone and
    // within whole functions under every OS ABI and execution mode (#541's L1).
    for (auto const pseudo: { arm64::Pseudo::Trap,
                              arm64::Pseudo::TrapIf,
                              arm64::Pseudo::TrapIfZero,
                              arm64::Pseudo::TrapIfPending,
                              arm64::Pseudo::Switch })
    {
        INFO(std::to_underlying(pseudo));
        CHECK(arm64::hasExpansionRow(pseudo));
    }
    constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldBranchTrapBytes.inc"
    });
    auto const texts = branchTrapTexts();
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

TEST_CASE("Arm64Expansion.absentPendingWordsAreOneHalfword")
{
    // A shared trap site's pending word (no subject present) is written by one movz of its low halfword, as
    // expandConstant() synthesized it before TrapSiteBody did: for every code a trap may name (#541's L1).
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const code:
         std::views::iota(uint8_t { 1 }, uint8_t { std::to_underlying(isoline::runtime::LastTrapCode) + 1 }))
    {
        INFO("code " << int { code });
        auto const word = machine::pendingTrapWord(static_cast<isoline::runtime::TrapCode>(code),
                                                   isoline::compiler::SubjectPresence::Absent);
        auto const steps = arm64::synthesizeConstant(word, arm64::OperandWidth::W32, memory);
        REQUIRE(steps.size() == 1);
        CHECK(steps[0].operation == arm64::SynthesisOperation::Movz);
        CHECK(steps[0].halfword == word);
        CHECK(steps[0].shift == 0);
    }
}
