// SPDX-License-Identifier: Apache-2.0
// arm64's pseudo-instruction bodies as post-allocation steps (#541's E21, arm64/ExpansionRows.def): each
// expansion against the bytes its C++ emitted before it became steps.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/ExpansionRows.hpp>
#include <isoline/compiler/arm64/FrameRows.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ExpansionInterpreter.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/testing/ExpansionWalks.hpp>
#include <isoline/compiler/testing/OldModuleBytes.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Interrupt.hpp>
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

/// One subject trap expanded alone: its pseudo, its condition or tested register, code, subject, for
/// TrapIfZeroSubject the subject's width, and, where it stores one, countdown.
struct TrapSubjectCase
{
    std::string_view name;                           ///< How the record names it.
    arm64::Pseudo pseudo;                            ///< TrapIfSubject or TrapIfZeroSubject.
    machine::MachineOperand tested;                  ///< b.cond's condition, or cbz's register.
    isoline::runtime::TrapCode code;                 ///< Its trap.
    arm64::GeneralRegister subject;                  ///< The subject's register.
    std::optional<arm64::GeneralRegister> countdown; ///< The countdown's register, where the site stores it.
    std::optional<arm64::OperandWidth> width {};     ///< The subject's width, where the pseudo names it.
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
          .countdown = std::nullopt,
          .width = arm64::OperandWidth::X64 },
        { .name = "TrapIfZeroSubject x6 UninitializedElement x7 countdown x15",
          .pseudo = arm64::Pseudo::TrapIfZeroSubject,
          .tested = allocated(GeneralRegister::X6),
          .code = TrapCode::UninitializedElement,
          .subject = GeneralRegister::X7,
          .countdown = GeneralRegister::X15,
          .width = arm64::OperandWidth::X64 },
        // An i32 subject, zero-extended by the site (#576).
        { .name = "TrapIfZeroSubject x2 UninitializedElement w4",
          .pseudo = arm64::Pseudo::TrapIfZeroSubject,
          .tested = allocated(GeneralRegister::X2),
          .code = TrapCode::UninitializedElement,
          .subject = GeneralRegister::X4,
          .countdown = std::nullopt,
          .width = arm64::OperandWidth::W32 },
        { .name = "TrapIfZeroSubject x6 UninitializedElement w7 countdown x15",
          .pseudo = arm64::Pseudo::TrapIfZeroSubject,
          .tested = allocated(GeneralRegister::X6),
          .code = TrapCode::UninitializedElement,
          .subject = GeneralRegister::X7,
          .countdown = GeneralRegister::X15,
          .width = arm64::OperandWidth::W32 },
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
        if (trapCase.width)
            operands.emplace_back(machine::Immediate { .value = std::to_underlying(*trapCase.width) });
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

/// A module of the context and poll families (#541's L2): loops whose back edges poll the countdown and the
/// interrupt flag, the countdown alone (a call in the loop polls at its callee's entry), calls that store the
/// countdown and take it past a leaf callee's entry, a trap that stores it, memory 0's base and bound, an
/// atomic wait and (with the observer polls) an atomic add, whose polls charge nothing, and a loop of a
/// function of vectors, whose slow path keeps the Float registers whole.
constexpr auto PollModule = std::string_view { R"((module
  (memory i64 1 1 shared)
  (func $g (param i32) (result i32)
    (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0))
  (func (param i32) (result i32)
    (loop $l (br_if $l (call $g (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))) (local.get 0))
  (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func (param i32) (result i32) (i32.add (call $leaf (local.get 0)) (call $leaf (local.get 0))))
  (func (param i32 i32) (result i32)
    (loop $l (local.set 0 (i32.div_u (local.get 0) (local.get 1))) (br_if $l (local.get 0)))
    (local.get 0))
  (func (param i64) (result i32) (i32.load (local.get 0)))
  (func (result i64) (memory.size))
  (func (param i64) (result i32) (memory.atomic.wait32 (local.get 0) (i32.const 0) (i64.const 0)))
  (func (param i64) (result i32) (i32.atomic.rmw.add (local.get 0) (i32.const 1)))
  (func (param i64 i32) (result i32)
    (loop $l (local.set 1 (i32.add (local.get 1) (i32.load (local.get 0))))
      (br_if $l (i32.wrap_i64 (local.tee 0 (i64.sub (local.get 0) (i64.const 4))))))
    (local.get 1))
  (func (param v128 i32) (result v128)
    (loop $l (local.set 0 (i32x4.add (local.get 0) (local.get 0)))
      (br_if $l (local.tee 1 (i32.sub (local.get 1) (i32.const 1)))))
    (local.get 0))
))" };

/// A module of 32-bit memory 0, whose accesses its guard pages check (#541's L2): memory 0's base loaded
/// alone, its bound alone.
constexpr auto PollGuardModule = std::string_view { R"((module
  (memory 1)
  (func (param i32) (result i32) (i32.load (local.get 0)))
  (func (result i32) (memory.size))
  (func (param i32) (result i32) (i32.add (memory.size) (i32.load (local.get 0))))
))" };

/// Each function of @p wat compiled for arm64 under SystemV in Production mode, its config adjusted by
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
        testing::configFor(machine::Architecture::Arm64, isoline::runtime::ExecutionMode::Production, {});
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

/// One poll pseudo expanded alone (#541's L2): its name, pseudo, operands and whether its function holds
/// vectors.
struct PollUnitCase
{
    std::string name;                                   ///< How the record names it.
    arm64::Pseudo pseudo;                               ///< The pseudo.
    std::vector<machine::MachineOperand> operands;      ///< Its operands, allocated.
    machine::WideValues wide = machine::WideValues::No; ///< Whether its function holds a vector.
};

/// The assembler calls of each poll pseudo expanded alone through a FunctionLowering, its slow path after
/// the body (finish()): a poll, a poll of the countdown alone and a stored poll, at a site that charges a
/// step and at one that does not, in a function with and without vectors.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> pollUnitTexts()
{
    using arm64::GeneralRegister;
    using isoline::runtime::PollSite;
    auto const site = [](PollSite poll) {
        return machine::MachineOperand { machine::Immediate { .value = std::to_underlying(poll) } };
    };
    auto const clobber = machine::MachineOperand { machine::ClobberOperand {
        .convention = arm64::pseudoRows::Safepoint.convention } };
    auto cases = std::vector<PollUnitCase> {};
    for (auto const wide: { machine::WideValues::No, machine::WideValues::Yes })
        for (auto const& [poll, siteName]: { std::pair { PollSite::LoopBackEdge, "LoopBackEdge" },
                                             std::pair { PollSite::Atomic, "Atomic" } })
        {
            auto const suffix =
                std::format("{}{}", siteName, wide == machine::WideValues::Yes ? " wide" : "");
            cases.push_back(
                { std::format("Poll x3 x4 {}", suffix),
                  arm64::Pseudo::Poll,
                  { allocated(GeneralRegister::X3), allocated(GeneralRegister::X4), site(poll), clobber },
                  wide });
            cases.push_back({ std::format("PollCountdown x9 {}", suffix),
                              arm64::Pseudo::PollCountdown,
                              { allocated(GeneralRegister::X9), site(poll), clobber },
                              wide });
            cases.push_back({ std::format("PollStored {}", suffix),
                              arm64::Pseudo::PollStored,
                              { site(poll), clobber },
                              wide });
        }
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& unit: cases)
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = machine::MachineFunction { memory };
        auto const block = function.createBlock(machine::Hotness::Normal);
        if (unit.wide == machine::WideValues::Yes)
            std::ignore =
                function.createVirtualRegister(machine::RegisterClass::Float, machine::ValueWidth::Vector);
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

/// Every poll the record covers: each pseudo expanded alone, then each function of PollModule and
/// PollGuardModule under each OS ABI and execution mode, then without the Spectre guard and with the observer
/// polls.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> pollTexts()
{
    auto texts = pollUnitTexts();
    for (auto const wat: { PollModule, PollGuardModule })
        for (auto& text: isoline::compiler::testing::functionTextsOf(wat, machine::Architecture::Arm64))
            texts.push_back(std::move(text));
    for (auto& text: variantTextsOf(PollModule, "unguarded", [](isoline::compiler::CompileConfig& config) {
             config.spectre = isoline::compiler::SpectreGuard::Disabled;
         }))
        texts.push_back(std::move(text));
    for (auto& text: variantTextsOf(PollModule, "observed", [](isoline::compiler::CompileConfig& config) {
             config.observerPolls = isoline::compiler::ObserverPolls::Emitted;
         }))
        texts.push_back(std::move(text));
    return texts;
}

/// A module of every call an expansion makes (#541's L4): direct, of a callee that pops stack arguments and
/// one that keeps its context; dispatched through a table and a reference, whose host path moves each class
/// of argument, in registers and on the stack, to cells and its results back; imports of every class, some
/// typed leaf hosts' signatures; stubs; and tail calls through a row, which take the host path from their own
/// frame.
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
  (func (param i32) (result i32) (return_call $leaf (local.get 0)))
  (func (param i32) (result i32) (return_call $hostOne (local.get 0)))
  (func (param i32) (result i32) (return_call_indirect $t (type $one) (local.get 0) (local.get 0)))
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

/// The size and an FNV-1a hash of the arm64 code of the module @p wat under @p abi in @p mode.
[[nodiscard]] std::string codeHashOf(std::string_view wat,
                                     machine::OperatingSystemAbi abi,
                                     isoline::runtime::ExecutionMode mode)
{
    namespace testing = isoline::execution::testing;
    auto const module = testing::moduleOf(wat);
    auto config = testing::configFor(machine::Architecture::Arm64, mode, {});
    config.target.abi = abi;
    auto const code = testing::compileModule(*module, config);
    REQUIRE(code.has_value());
    auto const& compiled = (*code)->compiled();
    auto hash = uint64_t { 0xCBF2'9CE4'8422'2325 };
    for (auto const byte: std::as_bytes(std::span { compiled.code }))
        hash = (hash ^ std::to_integer<uint64_t>(byte)) * 0x100'0000'01B3U;
    return std::format("{} {:016x}", compiled.code.size(), hash);
}

/// Tail calls (#541's L5), between functions of every relation of their frames' costs and stack arguments: a
/// callee that costs less, more and the same; of fewer, more and as many stack arguments, over the frame
/// record too; with saves of both files and without a body; through rows of a Wasm function, a host's and one
/// without a tail entry; leaves only checked and charged functions, whose tail entries each kind reaches.
constexpr auto TailModule = std::string_view { R"((module
  (type $one (func (param i32) (result i32)))
  (type $two (func (param i32 i32) (result i32)))
  (type $wide (func (param i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32) (result i32)))
  (type $wider (func (param i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32) (result i32)))
  (type $results (func (param i32) (result i32 i32 i32 v128 f64 v128 f32 funcref i64 f64)))
  (import "h" "one" (func $hostOne (type $one)))
  (import "h" "wide" (func $hostWide (type $wide)))
  (import "h" "results" (func $hostResults (type $results)))
  (table $t 4 funcref)
  (elem (table $t) (i32.const 0) func $leaf $hostOne $big)
  (func $leaf (type $one) (local.get 0))
  (func $big (type $one) (local i64 i64 i64 i64 f64 f64 v128) (call $leaf (call $leaf (local.get 0))))
  (func $wideLeaf (type $wide) (i32.add (local.get 0) (local.get 11)))
  (func $widerCalls (type $wider) (call $leaf (local.get 17)))
  (func (type $one) (return_call $leaf (local.get 0)))
  (func (type $one) (return_call $big (local.get 0)))
  (func (type $one) (local i64 i64 i64 i64 i64 i64) (return_call $leaf (call $leaf (local.get 0))))
  (func (type $two) (return_call $leaf (local.get 1)))
  (func (type $one) (call $leaf (local.get 0)) (local.set 0) (return_call $big (local.get 0)))
  (func $grows (type $one) (return_call $wideLeaf (local.get 0) (local.get 0) (local.get 0) (local.get 0)
    (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)))
  (func $keeps (type $wide) (return_call $wideLeaf (local.get 11) (local.get 10) (local.get 9) (local.get 8)
    (local.get 7) (local.get 6) (local.get 5) (local.get 4) (local.get 3) (local.get 2) (local.get 1) (local.get 0)))
  (func $shrinks (type $wider) (return_call $wideLeaf (local.get 17) (local.get 16) (local.get 15) (local.get 14)
    (local.get 13) (local.get 12) (local.get 11) (local.get 10) (local.get 9) (local.get 8) (local.get 7) (local.get 6)))
  (func $overTheRecord (type $wide) (return_call $widerCalls (local.get 0) (local.get 1) (local.get 2) (local.get 3)
    (local.get 4) (local.get 5) (local.get 6) (local.get 7) (local.get 8) (local.get 9) (local.get 10) (local.get 11)
    (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)))
  (func (type $one) (return_call_indirect $t (type $one) (local.get 0) (local.get 0)))
  (func (type $one) (call $leaf (local.get 0)) (local.set 0)
    (return_call_indirect $t (type $one) (local.get 0) (local.get 0)))
  (func (param i32 (ref $wide)) (result i32) (return_call_ref $wide (local.get 0) (local.get 0) (local.get 0)
    (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
    (local.get 0) (local.get 1)))
  (func (type $one) (return_call $hostOne (local.get 0)))
  (func (type $wide) (return_call $hostWide (local.get 11) (local.get 10) (local.get 9) (local.get 8) (local.get 7)
    (local.get 6) (local.get 5) (local.get 4) (local.get 3) (local.get 2) (local.get 1) (local.get 0)))
  (func (type $results) (return_call $hostResults (local.get 0)))
  (func (type $one) (local $x f64) (local $y i64)
    (local.set $x (f64.convert_i32_s (call $leaf (local.get 0))))
    (local.set $y (i64.extend_i32_s (call $leaf (local.get 0))))
    (drop (call $leaf (local.get 0)))
    (return_call $big (i32.add (i32.trunc_f64_s (local.get $x)) (i32.wrap_i64 (local.get $y)))))
))" };

/// A module whose functions catch, so that its tail calls' host paths record their exits (#541's L5).
constexpr auto CatchTailModule = std::string_view { R"((module
  (type $one (func (param i32) (result i32)))
  (type $many (func (param i32) (result i32 i32 i32 i64)))
  (import "h" "one" (func $hostOne (type $one)))
  (import "h" "many" (func $hostMany (type $many)))
  (tag $e (param i32))
  (table $t 2 funcref)
  (elem (table $t) (i32.const 0) func $throws $hostOne)
  (func $throws (type $one) (throw $e (local.get 0)))
  (func (type $one)
    (block $h (result i32) (try_table (result i32) (catch $e $h) (call $throws (local.get 0))))
    (local.set 0) (return_call $hostOne (local.get 0)))
  (func (type $many)
    (drop (block $h (result i32) (try_table (result i32) (catch $e $h) (call $throws (local.get 0)))))
    (return_call $hostMany (local.get 0)))
  (func (type $one) (drop (call $throws (local.get 0)))
    (return_call_indirect $t (type $one) (local.get 0) (local.get 0)))
))" };

/// Each function of the tail call modules under each OS ABI and execution mode, its tail entries after it.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> tailCallTexts()
{
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& [name, wat]:
         { std::pair { "tails", TailModule }, std::pair { "catch tails", CatchTailModule } })
        for (auto& [function, hex]:
             isoline::compiler::testing::functionTextsOf(wat, machine::Architecture::Arm64))
            texts.emplace_back(std::format("{} {}", name, function), std::move(hex));
    // The whole code of each, its tail entries too, by size and hash.
    for (auto const& [name, wat]:
         { std::pair { "tails", TailModule }, std::pair { "catch tails", CatchTailModule } })
        for (auto const abi: { machine::OperatingSystemAbi::SystemV,
                               machine::OperatingSystemAbi::Windows,
                               machine::OperatingSystemAbi::Apple })
            for (auto const mode: { isoline::runtime::ExecutionMode::Production,
                                    isoline::runtime::ExecutionMode::Deterministic })
                texts.emplace_back(
                    std::format("{} code {} {}", name, std::to_underlying(abi), std::to_underlying(mode)),
                    codeHashOf(wat, abi, mode));
    return texts;
}

/// Each function of the call modules under each OS ABI and execution mode.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> callTexts()
{
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& [name, wat]:
         { std::pair { "calls", CallModule }, std::pair { "catch", CatchCallModule } })
        for (auto& [function, hex]:
             isoline::compiler::testing::functionTextsOf(wat, machine::Architecture::Arm64))
            texts.emplace_back(std::format("{} {}", name, function), std::move(hex));
    return texts;
}

/// The size and an FNV-1a hash of the code of a function that calls through a table inside a try_table, then
/// runs
/// @p operations xors: its host path, placed after them, records the call's return address, which lies past
/// adr's 1 MiB behind it from 70'000 on (#541's L4).
[[nodiscard]] std::string farExitTextOf(uint32_t operations)
{
    auto wat = std::string { R"((module (type $one (func (param i32) (result i32))) (table $t 1 funcref)
        (elem (table $t) (i32.const 0) func $leaf) (tag $e (param i32))
        (func $leaf (type $one) (throw $e (local.get 0)))
        (func (param i32 i32) (result i32)
          (local.set 0 (block $h (result i32) (try_table (result i32) (catch $e $h)
            (call_indirect $t (type $one) (local.get 0) (local.get 1))))) )" };
    for (auto const operation: std::views::iota(uint32_t { 0 }, operations))
        wat += std::format("(local.set {0} (i32.xor (local.get 0) (local.get 1)))", operation % 2);
    wat += "(local.get 0)))";
    return codeHashOf(wat, machine::OperatingSystemAbi::SystemV, isoline::runtime::ExecutionMode::Production);
}

} // namespace

namespace
{
/// Throws, catches and what follows them (#541's L6): payloads of every class, throw_ref, handlers whose pads
/// take values and a reference, a pad entered from a call, from a stub's wait and from a throw of its own
/// function, and a function that throws without a handler.
constexpr auto ExceptionModule = std::string_view { R"((module
  (type $one (func (param i32) (result i32)))
  (import "h" "one" (func $host (type $one)))
  (tag $e (param i32))
  (tag $wide (param i32 i64 f32 f64 v128 funcref exnref))
  (tag $none)
  (func $throws (type $one) (if (local.get 0) (then (throw $e (local.get 0)))) (local.get 0))
  (func (param i32 i64 f32 f64 v128 funcref exnref)
    (throw $wide (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5) (local.get 6)))
  (func (param exnref) (throw_ref (local.get 0)))
  (func (param i32) (result i32)
    (block $h (result i32) (try_table (result i32) (catch $e $h) (throw $e (local.get 0)))))
  (func (param i32) (result i32) (local i64 f64)
    (local.set 1 (i64.extend_i32_s (local.get 0))) (local.set 2 (f64.convert_i32_s (local.get 0)))
    (block $h (try_table (catch_all $h) (drop (call $throws (local.get 0))) (drop (call $host (local.get 0)))))
    (i32.add (i32.wrap_i64 (local.get 1)) (i32.trunc_f64_s (local.get 2))))
  (func (param i32) (result i32 i64 f32 f64 v128 funcref exnref)
    (block $h (result i32 i64 f32 f64 v128 funcref exnref)
      (try_table (catch $wide $h) (drop (call $throws (local.get 0)))) (unreachable)))
  (func (param i32) (result i32) (local $caught exnref)
    (block $outer (result i32)
      (try_table (catch $e $outer)
        (block $h (result i32 exnref)
          (try_table (catch_ref $e $h) (drop (call $throws (local.get 0))))
          (return (i32.const 0)))
        (local.set $caught) (drop) (throw_ref (local.get $caught)))
      (unreachable)))
  (func (param i32)
    (block $a (block $b (try_table (catch $none $a) (catch_all $b) (throw $none))) (throw $e (local.get 0))))
))" };

/// Each function of the exception module under each OS ABI and execution mode, then its whole code under each
/// ABI.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> exceptionTexts()
{
    auto texts = isoline::compiler::testing::functionTextsOf(ExceptionModule, machine::Architecture::Arm64);
    for (auto const abi: { machine::OperatingSystemAbi::SystemV,
                           machine::OperatingSystemAbi::Windows,
                           machine::OperatingSystemAbi::Apple })
        texts.emplace_back(std::format("code {}", std::to_underlying(abi)),
                           codeHashOf(ExceptionModule, abi, isoline::runtime::ExecutionMode::Production));
    return texts;
}
} // namespace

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
        // TrapIfZeroSubject's site zero-extends an i32's subject before it stores it, or stores it whole.
        auto const steps = pseudo == arm64::Pseudo::TrapIfZeroSubject ? 8U : 6U;
        CHECK(machine::deferredSectionOf(arm64::expansionRowOf(pseudo).used(), 0).size() == steps);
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

TEST_CASE("Arm64Expansion.pollsEmitTheOldBytes")
{
    // The polls are rows of ExpansionRows.def, their slow paths out-of-line sections: the countdown stored,
    // the registers the host call clobbers kept around PollSlow below the frame (the words in stp pairs, the
    // Float registers in pairs of d or one q each with vectors), the bytes given back, the countdown reloaded
    // and back; they emit what poll() and pollSlowPath() emitted, alone and within whole functions under
    // every OS ABI and execution mode, without the Spectre guard and with the observer polls (#541's L2).
    for (auto const pseudo: { arm64::Pseudo::Poll, arm64::Pseudo::PollCountdown, arm64::Pseudo::PollStored })
    {
        INFO(std::to_underlying(pseudo));
        REQUIRE(arm64::hasExpansionRow(pseudo));
        CHECK(machine::isWellFormedExpansion(arm64::expansionRowOf(pseudo).used())
              == machine::ExpansionWellFormedness::Ok);
    }
    constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldPollBytes.inc"
    });
    auto const texts = pollTexts();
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

TEST_CASE("Arm64Expansion.callsEmitTheOldBytes")
{
    // The calls are rows of post-allocation steps (#541's L4): a direct call, its callee's pop of the stack
    // arguments taken back and its context reloaded; a dispatched one, whose host path is a shared body of
    // steps (HostCallBody: the typed leaf branch, the arguments to their cells, CallHost, the results back);
    // a stub's, its exit recorded where it may unwind. They emit what the C++ they replace emitted, in every
    // function of the call modules under each OS ABI and execution mode.
    for (auto const pseudo:
         { arm64::Pseudo::CallDirect, arm64::Pseudo::CallDispatched, arm64::Pseudo::CallStub })
    {
        INFO(arm64::opcodeName(arm64::opcodeOf(pseudo)));
        CHECK(arm64::hasExpansionRow(pseudo));
    }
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

TEST_CASE("Arm64Expansion.farExitsEmitTheOldCode")
{
    // A host path records its dispatched call's return address as its exit: within adr's 1 MiB by one adr,
    // past it by an adr of its own address less the distance, made in x16. Both as the C++ before the rows
    // emitted them, by size and hash (Arm64Expansion.captureOldCallBytes at 3b5b03e7c, since removed, run on
    // the tree before HostCallBody), their host adapter's bytes as master's ef690f50f made them, merged
    // since, and their null slot's trap site zero-extending its index since #576.
    CHECK(farExitTextOf(1000) == "6588 e383418bf8bbedc1");
    CHECK(farExitTextOf(280'000) == "1122652 7d4b3698b346f2ef");
}

TEST_CASE("Arm64Expansion.tailCallsEmitTheOldBytes")
{
    // A tail call within whole functions: its arguments moved, its frame's release handed on, its row's paths
    // and its host path; and each module's whole code, whose tail entries the calls go to.
    // Not constexpr: its text takes most of the steps a constant may.
    auto const oldTexts = std::to_array<OldBytes>({
#include "testing/OldTailCallBytes.inc"
    });
    auto const texts = tailCallTexts();
    REQUIRE(texts.size() == oldTexts.size());
    for (auto const& [old, text]: std::views::zip(oldTexts, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.hex);
    }
}

TEST_CASE("Arm64Expansion.landingPadsEmitTheOldBytes")
{
    // Throws and handlers within whole functions: a throw's exit, the resume sequence, landing pads, the
    // pending exit.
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

namespace
{

/// The steps of ExpansionRowTable's row @p Row, a source of a compiled walk.
template <std::size_t Row>
struct TableRowSteps
{
    [[nodiscard]] static constexpr std::span<machine::ExpansionStep const> steps() noexcept
    {
        return arm64::ExpansionRowTable[Row].used();
    }
};

} // namespace

TEST_CASE("Arm64Expansion.compiledBodiesEmitWhatTheInterpreterDoes")
{
    // Every row, the shared trap site and the frame's sequences compiled at build time (#541's stage 7)
    // emit what the interpreter emits of them, their sections too, under every combination of the facts
    // their steps name (machine/testing/ExpansionWalks.hpp).
    using machine::testing::compiledWalkDifferences;
    auto failing = std::vector<std::size_t> {};
    [&]<std::size_t... Row>(std::index_sequence<Row...>) {
        ((compiledWalkDifferences<TableRowSteps<Row>>() == 0 ? void() : failing.push_back(Row)), ...);
    }(std::make_index_sequence<arm64::ExpansionRowTable.size()> {});
    CHECK(failing.empty());
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::TrapSiteBody>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::frameRows::PrologueSequence>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::frameRows::BodyEntrySequence>>() == 0);
    // The rest the lowering compiles (#541's stage 7): the bodies of calls' out-of-line paths, the frame's
    // other sequences, every tail entry in every shape, the exclusive loops and the hardening.
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::HostCallBody>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::HostTailBody>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::UntailedRowBody>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::frameRows::LandingPadSequence>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::frameRows::ResumeSequence>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::frameRows::BuiltFrameSteps>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::frameRows::PendingExitSteps>>() == 0);
    CHECK(compiledWalkDifferences<machine::ExpansionArraySteps<arm64::frameRows::AllocationSteps>>() == 0);
    auto failingTables = std::vector<std::size_t> {};
    [&]<std::size_t... Entry>(std::index_sequence<Entry...>) {
        ((compiledWalkDifferences<arm64::TailEntryStepsOf<Entry>>() == 0 ? void()
                                                                         : failingTables.push_back(Entry)),
         ...);
    }(std::make_index_sequence<arm64::TailEntryTable.size() * arm64::TailEntryShapeCount> {});
    [&]<std::size_t... Loop>(std::index_sequence<Loop...>) {
        ((compiledWalkDifferences<arm64::ExclusiveLoopSteps<Loop>>() == 0
              ? void()
              : failingTables.push_back(100 + Loop)),
         ...);
    }(std::make_index_sequence<arm64::ExclusiveLoopTable.size()> {});
    [&]<std::size_t... Row>(std::index_sequence<Row...>) {
        ((compiledWalkDifferences<machine::TableRowSteps<arm64::HardeningTable, Row>>() == 0
              ? void()
              : failingTables.push_back(200 + Row)),
         ...);
    }(std::make_index_sequence<arm64::HardeningTable.size()> {});
    CHECK(failingTables.empty());
}

namespace
{
/// A module of the stub calls arm64's stub rows make (#541's L6, StubRows.def): the GC's allocations of a
/// struct of every field class and of each array source (array.new_fixed past the host scratch's reach), and
/// each bulk array operation, array.copy's CopyElements (a StubCall step) among them.
constexpr auto StubCallModule = std::string_view { R"((module
  (type $s (struct (field i32) (field i64) (field f32) (field f64) (field v128) (field anyref)))
  (type $a (array (mut i32)))
  (type $f (array (mut funcref)))
  (data $d "\01\02\03\04\05\06\07\08")
  (elem $e func $g)
  (func $g)
  (func (param i32 i64 f32 f64 v128 anyref) (result (ref $s))
    (struct.new $s (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)))
  (func (result (ref $s)) (struct.new_default $s))
  (func (param i32) (result (ref $a)) (array.new $a (local.get 0) (local.get 0)))
  (func (param i32) (result (ref $a)) (array.new_default $a (local.get 0)))
  (func (param i32) (result (ref $a)) (array.new_data $a $d (local.get 0) (local.get 0)))
  (func (param i32) (result (ref $f)) (array.new_elem $f $e (local.get 0) (local.get 0)))
  (func (param (ref $a) i32) (array.fill $a (local.get 0) (local.get 1) (local.get 1) (local.get 1)))
  (func (param (ref $a) i32) (array.init_data $a $d (local.get 0) (local.get 1) (local.get 1) (local.get 1)))
  (func (param (ref $f) i32) (array.init_elem $f $e (local.get 0) (local.get 1) (local.get 1) (local.get 1)))
  (func (param (ref $a) (ref $a) i32)
    (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 2) (local.get 2)))
  (func (param i32) (result (ref $a)) (array.new_fixed $a 300 )" };

/// Each function of the stub call module under each OS ABI and execution mode.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> stubCallTexts()
{
    auto wat = std::string { StubCallModule };
    for ([[maybe_unused]] auto const operand: std::views::iota(0, 300))
        wat += " (local.get 0)";
    wat += ")))";
    return isoline::compiler::testing::functionTextsOf(wat, machine::Architecture::Arm64);
}
} // namespace

TEST_CASE("Arm64Expansion.stubCallsEmitTheOldBytes")
{
    // The stub calls of stub rows and of a StubCall step go through the call rows (#541's L6): each function
    // of the stub call module emits what the C++ stub call emitted, under each OS ABI and execution mode.
    // Not constexpr: its text takes most of the steps a constant may.
    auto const oldTexts = std::to_array<OldBytes>({
#include "testing/OldStubCallBytes.inc"
    });
    auto const texts = stubCallTexts();
    REQUIRE(texts.size() == oldTexts.size());
    for (auto const& [old, text]: std::views::zip(oldTexts, texts))
    {
        INFO(old.name);
        CHECK(std::format("stubs {}", text.first) == old.name);
        CHECK(text.second == old.hex);
    }
}
