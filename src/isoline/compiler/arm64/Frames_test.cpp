// SPDX-License-Identifier: Apache-2.0
// arm64's frames as post-allocation steps (#541's L3, arm64/FrameRows.def): the prologue and the epilogue of
// every OS ABI under each hardening, and the frame's other pseudo-instructions, against the bytes and frame
// records their C++ (FunctionLowering::prologue(), leaveFrame(), entrySlowPath(), loadIncoming(),
// expandMoveConstant(), expandAllocateStack()) emitted before they became steps.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <iterator>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/RowContextEntry.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/arm64/BranchLayout.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/ExpansionRows.hpp>
#include <isoline/compiler/arm64/FrameRows.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/Frames.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/testing/OldModuleBytes.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace
{

namespace machine = isoline::compiler::machine;
namespace arm64 = isoline::compiler::arm64;
using arm64::GeneralRegister;
using isoline::compiler::ReturnAddressSigning;
using machine::FrameLayout;
using machine::MachineOperand;

/// Texts of recorded cases: each its name, then its bytes or records.
using Texts = std::vector<std::pair<std::string, std::string>>;

/// One recorded frame: what it is, and its bytes (or records) as text.
struct OldBytes
{
    std::string_view name; ///< The case.
    std::string_view hex;  ///< Its bytes as hex, or its frame records.
};

/// The text of @p frames and @p records: each frame's offset, bytes, prologue bytes and signing, then its
/// records' prologue offset, operation, register and size.
[[nodiscard]] std::string framesTextOf(std::span<isoline::compiler::FrameDescription const> frames,
                                       std::span<isoline::compiler::UnwindRecord const> records)
{
    auto text = std::string {};
    for (auto const& frame: frames)
    {
        text += std::format("[{} {} {} {}:",
                            frame.functionOffset,
                            frame.functionBytes,
                            frame.prologueBytes,
                            std::to_underlying(frame.signing));
        for (auto const& record: records.subspan(frame.firstRecord, frame.recordCount))
            text += std::format(" {}/{}/{}/{}",
                                record.prologueOffset,
                                std::to_underlying(record.operation),
                                record.registerNumber,
                                record.size);
        text += "]";
    }
    return text;
}

[[nodiscard]] MachineOperand immediate(int64_t value)
{
    return machine::Immediate { .value = value };
}

/// One frame of the harness cases: its name and layout.
struct LayoutCase
{
    std::string_view name; ///< How the record names it.
    FrameLayout frame;     ///< Its layout.
};

/// The set of General registers @p generals and Float registers @p floats, by number.
[[nodiscard]] machine::RegisterSet savedSet(std::initializer_list<uint8_t> generals,
                                            std::initializer_list<uint8_t> floats)
{
    auto set = machine::RegisterSet {};
    for (auto const number: generals)
        set = set.with({ .registerClass = machine::RegisterClass::General, .number = number });
    for (auto const number: floats)
        set = set.with({ .registerClass = machine::RegisterClass::Float, .number = number });
    return set;
}

/// The layouts the harness cases cover: no body, a small one, saves in pairs, alone and with gaps of both
/// files, the context slot, bodies at a page's edge and past it (one sub and two, the probe's count of one
/// instruction and of two), and past 16 MiB with and without a rest past its pages.
[[nodiscard]] std::vector<LayoutCase> layoutCases()
{
    constexpr auto Page = arm64::ProbePageBytes;
    constexpr auto Large = uint64_t { 1 } << 24U;
    return {
        { .name = "empty", .frame = { .totalBytes = 16 } },
        { .name = "small", .frame = { .totalBytes = 64 } },
        { .name = "pair", .frame = { .totalBytes = 48, .calleeSaved = savedSet({ 19, 20 }, {}) } },
        { .name = "odd", .frame = { .totalBytes = 48, .calleeSaved = savedSet({ 19, 20, 21 }, {}) } },
        { .name = "gaps",
          .frame = { .totalBytes = 96, .calleeSaved = savedSet({ 19, 21, 22 }, { 8, 10, 11 }) } },
        { .name = "every save",
          .frame = { .totalBytes = 16 + 128 + 32,
                     .calleeSaved =
                         savedSet({ 19, 20, 21, 22, 23, 24, 25, 26 }, { 8, 9, 10, 11, 12, 13, 14, 15 }) } },
        { .name = "context",
          .frame = { .totalBytes = 64, .calleeSaved = savedSet({ 19 }, {}), .contextSlotBytes = 8 } },
        { .name = "unchecked edge", .frame = { .totalBytes = 1024 } },
        { .name = "page", .frame = { .totalBytes = 16 + Page } },
        { .name = "past a page", .frame = { .totalBytes = 16 + Page + 32 } },
        { .name = "pages", .frame = { .totalBytes = 16 + (3 * Page) } },
        { .name = "many pages",
          .frame = { .totalBytes = 48 + (uint64_t { 0x123 } * Page) + 48,
                     .calleeSaved = savedSet({ 19 }, { 8 }) } },
        { .name = "below 16 MiB", .frame = { .totalBytes = Large - 16 } },
        { .name = "16 MiB", .frame = { .totalBytes = 16 + Large } },
        { .name = "huge",
          .frame = { .totalBytes = 32 + (uint64_t { 0x12345 } * Page) + 0x670,
                     .calleeSaved = savedSet({ 19 }, {}) } },
    };
}

/// One Entry pseudo-instruction of the harness cases: its name and operands (the poll, the frame, the cost
/// and, where the caller passed stack arguments, their bytes); none for a function without one.
struct EntryCase
{
    std::string_view name;                              ///< How the record names it.
    std::vector<int64_t> entry;                         ///< Its operands; empty for no Entry.
    machine::WideValues wide = machine::WideValues::No; ///< Whether the function holds vectors.
};

[[nodiscard]] std::vector<EntryCase> entryCases()
{
    constexpr auto Charge = int64_t { std::to_underlying(arm64::EntryFrame::Charge) };
    constexpr auto Check = int64_t { std::to_underlying(arm64::EntryFrame::Check) };
    return {
        { .name = "none", .entry = {} },
        { .name = "nothing", .entry = { 0, 0, 0 } },
        { .name = "poll charge", .entry = { 1, Charge, 5 } },
        { .name = "poll wide", .entry = { 1, 0, 0 }, .wide = machine::WideValues::Yes },
        { .name = "charge nothing", .entry = { 0, Charge, 0 } },
        { .name = "charge pages", .entry = { 0, Charge, 0x3000 } },
        { .name = "charge both", .entry = { 0, Charge, 0x3005 } },
        { .name = "check", .entry = { 0, Check, 7 } },
        { .name = "poll check both", .entry = { 1, Check, 0x3005 } },
        { .name = "charge 24 bits", .entry = { 0, Charge, int64_t { 1 } << 24U } },
        { .name = "charge wide", .entry = { 1, Charge, 0x1234'5678 } },
        { .name = "check wide", .entry = { 0, Check, 0x1234'5678'9ABC } },
        { .name = "check logical", .entry = { 0, Check, 0x00FF'0000'00FF } },
    };
}

/// One hardening of the harness cases: BTI's landing pads and the return address's signing, each on and off.
struct HardeningCase
{
    std::string_view name;     ///< How the record names it.
    arm64::OsHardeningRow row; ///< Its row.
};

[[nodiscard]] std::vector<HardeningCase> hardeningCases()
{
    using enum arm64::LandingPads;
    constexpr auto Abi = machine::OperatingSystemAbi::SystemV;
    return {
        { .name = "plain", .row = { .abi = Abi, .pads = None, .signing = ReturnAddressSigning::None } },
        { .name = "bti", .row = { .abi = Abi, .pads = Bti, .signing = ReturnAddressSigning::None } },
        { .name = "pac",
          .row = { .abi = Abi, .pads = None, .signing = ReturnAddressSigning::KeyASpModifier } },
        { .name = "bti+pac",
          .row = { .abi = Abi, .pads = Bti, .signing = ReturnAddressSigning::KeyASpModifier } },
    };
}

/// Whether a function of the harness cases binds its tail entries, which repeat what its prologue did.
enum class TailEntries : uint8_t
{
    None,  ///< It has none.
    Bound, ///< One per TailEntryKind.
};

/// A register operand of @p reg, as the register allocator leaves a Def.
[[nodiscard]] MachineOperand allocated(machine::PhysicalRegister reg)
{
    return machine::RegisterOperand { .name = machine::RegisterName::of(reg),
                                      .role = machine::OperandRole::Def };
}

/// A function's lowering over a buffer of its own, with no instruction but its Entry, if any, every branch to
/// a label anywhere in the function in one form: a short one, or a relaxed one, which shows which branches
/// relax.
class FrameHarness
{
  public:
    FrameHarness(FrameLayout frame,
                 arm64::OsHardeningRow const& hardening,
                 EntryCase const& entry,
                 arm64::BranchForm form,
                 TailEntries tailEntries = TailEntries::None,
                 isoline::compiler::RowContextEntry contextEntry =
                     isoline::compiler::RowContextEntry::SameInstanceKept):
        _function { _memory,
                    machine::ContextReload::None,
                    machine::ContextSlot::None,
                    isoline::compiler::SpeculationBarrier::None,
                    contextEntry },
        _frame { frame },
        _forms(MostFarBranches, form),
        _ownTailEntries(tailEntries == TailEntries::Bound ? machine::TailEntryKinds : 0),
        _hardening { hardening }
    {
        std::ranges::generate(_ownTailEntries, [&] { return _buffer.createLabel(); });
        if (entry.wide == machine::WideValues::Yes)
            std::ignore =
                _function.createVirtualRegister(machine::RegisterClass::Float, machine::ValueWidth::Vector);
        if (entry.entry.empty())
            return;
        auto operands = std::vector<MachineOperand> {};
        for (auto const value: entry.entry)
            operands.push_back(immediate(value));
        std::ignore = _function.append(_block, arm64::opcodeOf(arm64::Pseudo::Entry), operands);
    }

    /// The text of what @p emit emits through the function's lowering, its out-of-line paths and exits after
    /// it: its bytes as hex, then its frame records.
    template <typename Emit>
    [[nodiscard]] std::string textOf(Emit const& emit)
    {
        auto const labels = machine::ModuleLabels { .functions = _functions,
                                                    .ownTailEntries = _ownTailEntries,
                                                    .trapExit = _buffer.createLabel() };
        auto lowering = arm64::FunctionLowering { _function, _frame, labels, _hardening, _memory };
        auto inner = arm64::BufferAssembler { _buffer, _blockLabels, _memory };
        auto assembler = arm64::FarBranchAssembler { inner, _forms, nullptr };
        emit(lowering, assembler);
        lowering.finish(assembler);
        _buffer.bind(labels.trapExit);
        _buffer.bind(_functions.front()); // what a direct call names
        REQUIRE(_buffer.resolve().has_value());
        return isoline::compiler::testing::hexOfBytes(std::as_bytes(_buffer.bytes())) + " "
               + framesTextOf(_buffer.frames(), _buffer.unwindRecords());
    }

    /// The text of the tail call @p pseudo of @p operands, a function's last instruction, its out-of-line
    /// paths after it: the module's callees have tail entries where @p callees says so. A label's distance
    /// past the code tells which it branches to: the callee's own entry, then its tail entries by kind.
    [[nodiscard]] std::string tailTextOf(arm64::Pseudo pseudo,
                                         std::vector<MachineOperand> const& operands,
                                         TailEntries callees)
    {
        auto const instruction = _function.append(_block, arm64::opcodeOf(pseudo), operands);
        auto entries =
            std::vector<machine::CodeLabel>(callees == TailEntries::Bound ? machine::TailEntryKinds : 0);
        std::ranges::generate(entries, [&] { return _buffer.createLabel(); });
        auto const labels = machine::ModuleLabels { .functions = _functions,
                                                    .tailEntries = entries,
                                                    .trapExit = _buffer.createLabel() };
        auto lowering = arm64::FunctionLowering { _function, _frame, labels, _hardening, _memory };
        auto inner = arm64::BufferAssembler { _buffer, _blockLabels, _memory };
        auto assembler = arm64::FarBranchAssembler { inner, _forms, nullptr };
        lowering.beginBody();
        lowering.expand(assembler, instruction, pseudo, _function.operands(instruction));
        lowering.finish(assembler);
        _buffer.bind(labels.trapExit);
        auto const bindNext = [this](machine::CodeLabel label) {
            _buffer.emitLittleEndian(0, 4);
            _buffer.bind(label);
        };
        bindNext(_functions.front());
        std::ranges::for_each(entries, bindNext);
        REQUIRE(_buffer.resolve().has_value());
        return isoline::compiler::testing::hexOfBytes(std::as_bytes(_buffer.bytes())) + " "
               + framesTextOf(_buffer.frames(), _buffer.unwindRecords());
    }

    /// The text of the call @p pseudo of @p operands, its out-of-line paths after it: they read the operands
    /// of the function's instruction.
    [[nodiscard]] std::string callTextOf(arm64::Pseudo pseudo, std::vector<MachineOperand> const& operands)
    {
        auto const instruction = _function.append(_block, arm64::opcodeOf(pseudo), operands);
        return textOf([&](auto& lowering, auto& assembler) {
            lowering.beginBody();
            lowering.expand(assembler, instruction, pseudo, _function.operands(instruction));
        });
    }

    /// The text of a throw's exit, the resume sequence and the pending exit after it (#541's L6).
    [[nodiscard]] std::string throwTextOf()
    {
        auto const operands = std::vector { allocated(arm64::physical(GeneralRegister::X0)) };
        auto const instruction =
            _function.append(_block, arm64::opcodeOf(arm64::Pseudo::ThrowExit), operands);
        return textOf([&](auto& lowering, auto& assembler) {
            lowering.beginBody();
            lowering.expand(
                assembler, instruction, arm64::Pseudo::ThrowExit, _function.operands(instruction));
        });
    }

    /// The text of what a landing pad opens with: the entry of a block an exceptional edge goes to (#541's
    /// L6).
    [[nodiscard]] std::string landingPadTextOf()
    {
        auto const pad = _function.createBlock(machine::Hotness::Cold);
        _function.setEdges(_block,
                           std::array { machine::EdgeTo {
                               .target = pad, .arguments = {}, .kind = machine::EdgeKind::Exceptional } });
        _blockLabels.push_back(_buffer.createLabel());
        return textOf([&](auto& lowering, auto& assembler) { lowering.enterBlock(assembler, pad); });
    }

  private:
    static constexpr auto MostFarBranches = std::size_t { 64 };

    std::pmr::monotonic_buffer_resource _memory {};
    machine::MachineFunction _function;
    machine::BlockId _block = _function.createBlock(machine::Hotness::Normal);
    FrameLayout _frame;
    machine::CodeBuffer _buffer { _memory };
    std::vector<machine::CodeLabel> _blockLabels { _buffer.createLabel() };
    std::vector<machine::CodeLabel> _functions { _buffer.createLabel() };
    std::vector<arm64::BranchForm> _forms;
    std::vector<machine::CodeLabel> _ownTailEntries;
    arm64::OsHardeningRow _hardening;
};

/// Each prologue of the harness cases, its out-of-line paths and exits after it: every layout and entry in
/// both branch forms under the default hardening, and every hardening of a few of them; then the tail entries
/// after it.
[[nodiscard]] Texts prologueTexts()
{
    auto texts = Texts {};
    auto const add = [&](std::string_view name,
                         LayoutCase const& layout,
                         EntryCase const& entry,
                         HardeningCase const& hardening,
                         arm64::BranchForm form,
                         TailEntries tails) {
        auto harness = FrameHarness { layout.frame, hardening.row, entry, form, tails };
        texts.emplace_back(
            std::format("prologue {} {} {} {}", name, hardening.name, layout.name, entry.name),
            harness.textOf([](auto& lowering, auto& assembler) { lowering.prologue(assembler); }));
    };
    auto const layouts = layoutCases();
    auto const entries = entryCases();
    auto const hardenings = hardeningCases();
    for (auto const& layout: layouts)
        for (auto const& entry: entries)
            add("short", layout, entry, hardenings.back(), arm64::BranchForm::Short, TailEntries::None);
    for (auto const& entry: entries)
        for (auto const& hardening: hardenings)
        {
            add("far", layouts[4], entry, hardening, arm64::BranchForm::Relaxed, TailEntries::None);
            if (!entry.entry.empty())
                add("tails", layouts[4], entry, hardening, arm64::BranchForm::Short, TailEntries::Bound);
        }
    return texts;
}

/// Each epilogue of the harness cases (Pseudo::Return): by hardening, layout and the bytes of the stack
/// arguments it pops.
[[nodiscard]] Texts epilogueTexts()
{
    auto texts = Texts {};
    auto const operands = std::vector<MachineOperand>(4, immediate(0));
    for (auto const& hardening: hardeningCases())
        for (auto const& layout: layoutCases())
            for (auto const popped:
                 { int64_t { 0 }, int64_t { 16 }, int64_t { 0x3010 }, int64_t { 0x123'4560 } })
            {
                auto const entry = EntryCase { .name = {},
                                               .entry = popped != 0 ? std::vector<int64_t> { 0, 0, 0, popped }
                                                                    : std::vector<int64_t> { 0, 0, 0 } };
                auto harness = FrameHarness { layout.frame, hardening.row, entry, arm64::BranchForm::Short };
                texts.emplace_back(std::format("epilogue {} {} {}", hardening.name, layout.name, popped),
                                   harness.textOf([&](auto& lowering, auto& assembler) {
                                       lowering.beginBody();
                                       lowering.expand(assembler, 0, arm64::Pseudo::Return, operands);
                                   }));
            }
    return texts;
}

/// Each pseudo-instruction of the frame that needs its lowering, expanded alone: a stack parameter of each
/// class at offsets within the scaled reach of its load, past it, at its unscaled ones and past 16 MiB; and
/// the instance context's register restored.
[[nodiscard]] Texts loweredPseudoTexts()
{
    using arm64::Pseudo;
    auto texts = Texts {};
    auto const plain = hardeningCases().front();
    auto const none = EntryCase { .name = {}, .entry = {} };
    auto const add =
        [&](std::string name, FrameLayout frame, Pseudo pseudo, std::vector<MachineOperand> const& operands) {
            auto harness = FrameHarness { frame, plain.row, none, arm64::BranchForm::Short };
            texts.emplace_back("pseudo " + std::move(name),
                               harness.textOf([&](auto& lowering, auto& assembler) {
                                   lowering.beginBody();
                                   lowering.expand(assembler, 0, pseudo, operands);
                               }));
        };
    auto const float3 =
        machine::PhysicalRegister { .registerClass = machine::RegisterClass::Float, .number = 3 };
    for (auto const& [pseudo, name, reg]:
         { std::tuple { Pseudo::LoadIncomingGeneral, "general", arm64::physical(GeneralRegister::X5) },
           std::tuple { Pseudo::LoadIncomingFloat, "float", float3 },
           std::tuple { Pseudo::LoadIncomingVector, "vector", float3 } })
        for (auto const& [total, offset]: { std::pair<uint64_t, int64_t> { 16, 0 },
                                            std::pair<uint64_t, int64_t> { 32, 8 },
                                            std::pair<uint64_t, int64_t> { 32'736, 24 },
                                            std::pair<uint64_t, int64_t> { 32'752, 16 },
                                            std::pair<uint64_t, int64_t> { 65'520, 0 },
                                            std::pair<uint64_t, int64_t> { 65'520, 16 },
                                            std::pair<uint64_t, int64_t> { 65'520, 24 },
                                            std::pair<uint64_t, int64_t> { 0xFF'FFF0, 0 },
                                            std::pair<uint64_t, int64_t> { 0x123'4560, 8 },
                                            std::pair<uint64_t, int64_t> { 0x123'4560, 16 } })
            add(std::format("incoming {} {} {}", name, total, offset),
                FrameLayout { .totalBytes = total },
                pseudo,
                { allocated(reg), immediate(offset) });
    add("restore context",
        FrameLayout { .totalBytes = 16 },
        Pseudo::RestoreInstanceContext,
        { allocated(arm64::physical(GeneralRegister::X20)) });
    return texts;
}

/// The operands of a tail call of @p layout: @p lead, then no argument in a register, and @p trailing.
[[nodiscard]] std::vector<MachineOperand> tailOperands(arm64::CallLayout const& layout,
                                                       std::initializer_list<int64_t> lead,
                                                       std::vector<int64_t> const& trailing)
{
    auto operands = std::vector<MachineOperand>(layout.size(), immediate(0));
    std::ranges::transform(lead, operands.begin(), immediate);
    std::ranges::transform(trailing, std::back_inserter(operands), immediate);
    return operands;
}

/// Each tail call of the harness cases (#541's L5): of a module's function and through a dispatch row, by the
/// bytes of stack arguments that came in and go out, by what its frame's release leaves to the callee's tail
/// entry (nothing, less, as much and more than the callee's cost, one constant and several), with tail
/// entries in the module and without, where it releases its frame itself; by layout, hardening, branch form
/// and the policy of entering the row's context.
[[nodiscard]] Texts tailCallTexts()
{
    using arm64::Pseudo;
    using isoline::compiler::RowContextEntry;
    constexpr auto None = arm64::NoPendingRelease;
    auto texts = Texts {};
    auto const layouts = layoutCases();
    auto const hardenings = hardeningCases();
    auto const i32 = int64_t { std::to_underlying(isoline::compiler::intermediate::Type::I32) };
    struct Shape
    {
        LayoutCase const& layout;
        HardeningCase const& hardening;
        int64_t incoming = 0;
        int64_t outgoing = 0;
        arm64::BranchForm form = arm64::BranchForm::Short;
        RowContextEntry context = RowContextEntry::SameInstanceKept;
    };
    auto const nameOf = [](Shape const& shape) {
        return std::format("{} {} {}->{} {}{}",
                           shape.hardening.name,
                           shape.layout.name,
                           shape.incoming,
                           shape.outgoing,
                           shape.form == arm64::BranchForm::Short ? "short" : "far",
                           shape.context == RowContextEntry::AlwaysLoaded ? " loaded" : "");
    };
    auto const harnessOf = [](Shape const& shape) {
        auto const entry =
            EntryCase { .name = {},
                        .entry = shape.incoming != 0 ? std::vector<int64_t> { 0, 0, 0, shape.incoming }
                                                     : std::vector<int64_t> { 0, 0, 0 } };
        return FrameHarness { shape.layout.frame, shape.hardening.row, entry,
                              shape.form,         TailEntries::None,   shape.context };
    };
    auto const direct = [&](Shape const& shape, int64_t pending, int64_t callee, TailEntries callees) {
        auto harness = harnessOf(shape);
        auto const operands =
            tailOperands(arm64::pseudoRows::TailDirectLayout,
                         { 0, pending, callee, 0 },
                         shape.outgoing != 0 ? std::vector { shape.outgoing } : std::vector<int64_t> {});
        texts.emplace_back(std::format("tail direct {} {}/{} {}",
                                       nameOf(shape),
                                       pending,
                                       callee,
                                       callees == TailEntries::Bound ? "entries" : "none"),
                           harness.tailTextOf(Pseudo::TailCallDirect, operands, callees));
    };
    auto const dispatched = [&](Shape const& shape, int64_t pending, TailEntries callees) {
        auto harness = harnessOf(shape);
        // Its outgoing bytes are its signature's: eight i32 in registers, each two past them 16 bytes.
        auto const count = shape.outgoing == 0 ? 1 : 8 + (shape.outgoing / 8);
        auto trailing = std::vector<int64_t> { count };
        trailing.insert(trailing.end(), static_cast<std::size_t>(count), i32);
        auto operands = tailOperands(arm64::pseudoRows::TailDispatchedLayout, { 0, pending, 0 }, trailing);
        operands[0] = allocated(arm64::physical(GeneralRegister::X9));
        texts.emplace_back(std::format("tail dispatched {} {} {}",
                                       nameOf(shape),
                                       pending,
                                       callees == TailEntries::Bound ? "entries" : "none"),
                           harness.tailTextOf(Pseudo::TailCallDispatched, operands, callees));
    };
    auto const both = [&](Shape const& shape) {
        direct(shape, None, 5, TailEntries::Bound);
        dispatched(shape, None, TailEntries::Bound);
    };
    // The frame's end: every layout, nothing moved, under each hardening.
    for (auto const& layout: layouts)
        for (auto const& hardening: hardenings)
            both({ .layout = layout, .hardening = hardening });
    // The stack arguments moved: fewer, as many and more than came in, over the saves and the record too.
    auto const area = LayoutCase { .name = "area",
                                   .frame = { .totalBytes = 16 + 32 + 256 + 32,
                                              .calleeSaved = savedSet({ 19, 20, 21 }, { 8 }) } };
    auto const wide = LayoutCase { .name = "wide area", .frame = { .totalBytes = 16 + 0x3000 } };
    for (auto const* layout: { &area, &wide })
        for (auto const& hardening: hardenings)
            for (auto const incoming: { int64_t { 0 }, int64_t { 16 }, int64_t { 64 }, int64_t { 0x3010 } })
                for (auto const outgoing: { int64_t { 0 }, int64_t { 16 }, int64_t { 64 }, int64_t { 256 } })
                    both({ .layout = *layout,
                           .hardening = hardening,
                           .incoming = incoming,
                           .outgoing = outgoing });
    // More than one immediate adds: the source's offset, the destination's and the stack pointer's.
    both({ .layout = wide, .hardening = hardenings.back(), .incoming = 0x123'4560, .outgoing = 0x2010 });
    both({ .layout = wide, .hardening = hardenings.back(), .incoming = 0x123'4560 });
    // The release: each relation of the costs, by one constant and by several.
    auto const plain = Shape { .layout = area, .hardening = hardenings.back() };
    for (auto const callees: { TailEntries::None, TailEntries::Bound })
    {
        for (auto const& [pending, callee]: { std::pair<int64_t, int64_t> { 5, 5 },
                                              std::pair<int64_t, int64_t> { 7, 5 },
                                              std::pair<int64_t, int64_t> { 5, 7 },
                                              std::pair<int64_t, int64_t> { 0x1'2345'6789, 5 },
                                              std::pair<int64_t, int64_t> { 5, 0x1'2345'6789 },
                                              std::pair<int64_t, int64_t> { 0, 0 } })
            direct(plain, pending, callee, callees);
        for (auto const pending: { int64_t { 0 }, int64_t { 5 }, int64_t { 0x1'2345'6789 } })
            dispatched(plain, pending, callees);
    }
    // The row's context entered by each policy, and the branches relaxed. A kept context's one branch spans
    // one instruction, which no layout relaxes: relaxed under the other policy alone.
    for (auto const pending: { None, int64_t { 5 } })
        for (auto const& [form, context]:
             { std::pair { arm64::BranchForm::Short, RowContextEntry::SameInstanceKept },
               std::pair { arm64::BranchForm::Short, RowContextEntry::AlwaysLoaded },
               std::pair { arm64::BranchForm::Relaxed, RowContextEntry::AlwaysLoaded } })
            dispatched({ .layout = area,
                         .hardening = hardenings.back(),
                         .outgoing = 16,
                         .form = form,
                         .context = context },
                       pending,
                       TailEntries::Bound);
    return texts;
}

/// What throws and handlers add to a function's code (#541's L6), under each hardening, its branches short
/// and relaxed: a throw's exit with the resume sequence after it, and a landing pad's opening.
[[nodiscard]] Texts exceptionTexts()
{
    auto texts = Texts {};
    auto const none = EntryCase { .name = {}, .entry = {} };
    auto const frame = FrameLayout { .totalBytes = 64, .contextSlotBytes = 8 };
    for (auto const& hardening: hardeningCases())
        for (auto const form: { arm64::BranchForm::Short, arm64::BranchForm::Relaxed })
        {
            auto const name =
                std::format("{} {}", hardening.name, form == arm64::BranchForm::Short ? "short" : "far");
            texts.emplace_back("exception throw " + name,
                               FrameHarness { frame, hardening.row, none, form }.throwTextOf());
            texts.emplace_back("exception pad " + name,
                               FrameHarness { frame, hardening.row, none, form }.landingPadTextOf());
        }
    return texts;
}

/// Each frame-free pseudo-instruction expanded alone as a body of its own (emitBody()): constants of every
/// rule of their synthesis at both widths, and stack allocations of the layouts' sizes.
[[nodiscard]] Texts frameFreeTexts()
{
    using arm64::Pseudo;
    auto texts = Texts {};
    auto const add = [&](std::string name, Pseudo pseudo, std::vector<MachineOperand> const& operands) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = machine::MachineFunction { memory };
        auto const block = function.createBlock(machine::Hotness::Normal);
        std::ignore = function.append(block, arm64::opcodeOf(pseudo), operands);
        auto const order =
            machine::BlockOrder { std::pmr::vector<machine::BlockId>({ block }, &memory), 1, memory };
        auto buffer = machine::CodeBuffer { memory };
        auto const blockLabels = std::vector { buffer.createLabel() };
        auto assembler = arm64::BufferAssembler { buffer, blockLabels, memory };
        auto const forms = std::vector { arm64::BranchForm::Short };
        arm64::emitBody(function, order, forms, assembler, nullptr, memory, nullptr);
        REQUIRE(buffer.resolve().has_value());
        texts.emplace_back("pseudo " + std::move(name),
                           isoline::compiler::testing::hexOfBytes(std::as_bytes(buffer.bytes())) + " "
                               + framesTextOf(buffer.frames(), buffer.unwindRecords()));
    };
    for (auto const width: { arm64::OperandWidth::W32, arm64::OperandWidth::X64 })
        for (auto const value: { uint64_t { 0 },
                                 uint64_t { 1 },
                                 uint64_t { 0x1234'0000 },
                                 uint64_t { 0x1234'5678 },
                                 uint64_t { 0xFFFF'FFFF },
                                 uint64_t { 0xFFFF'1234 },
                                 uint64_t { 0x00FF'00FF },
                                 uint64_t { 0x1234'5678'9ABC },
                                 uint64_t { 0x1234'5678'9ABC'DEF0 },
                                 uint64_t { 0xFFFF'FFFF'FFFF'FFFF },
                                 uint64_t { 0xFFFF'FFFF'1234'5678 },
                                 uint64_t { 0x5555'5555'5555'1234 },
                                 uint64_t { 0x5555'5555'5555'5555 } })
            add(std::format("constant {} {:x}", std::to_underlying(width), value),
                Pseudo::MoveConstant,
                { allocated(arm64::physical(GeneralRegister::X9)),
                  immediate(static_cast<int64_t>(value)),
                  immediate(std::to_underlying(width)) });
    for (auto const bytes: { uint64_t { 0 },
                             uint64_t { 16 },
                             uint64_t { 4080 },
                             uint64_t { 4096 },
                             uint64_t { 4112 },
                             uint64_t { 0x3000 },
                             uint64_t { 0x3010 },
                             uint64_t { 0xFF'FFF0 },
                             uint64_t { 0x100'0000 },
                             uint64_t { 0x1234'5670 },
                             uint64_t { 0xFFFF'FFF0 } })
        add(std::format("allocate {:x}", bytes),
            Pseudo::AllocateStack,
            { immediate(static_cast<int64_t>(bytes)) });
    return texts;
}

/// A module of the frames' shapes: a leaf (a frame only checked), its caller (charged, the native check),
/// stack parameters of each class (LoadIncoming*, a ret that pops them) and their caller, vector constants
/// (LoadVectorConstant's idioms and pool), results on the stack and a dispatched call
/// (RestoreInstanceContext). A frame past a page is the harness cases' (its code would pass a string
/// literal's limit here).
[[nodiscard]] std::string frameModule()
{
    return std::string { R"((module
  (type $leafType (func (param i32) (result i32)))
  (table 1 funcref)
  (elem (i32.const 0) $leaf)
  (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func (param i32) (result i32) (call $leaf (local.get 0)))
  (func $many (param i32 i32 i32 i32 i32 i32 i32 i32 f64 f64 f64 f64 f64 f64 f64 f64 f64 f64 v128) (result i32)
    (i32.add (i32.add (local.get 7) (i32.trunc_f64_s (local.get 17))) (i32x4.extract_lane 1 (local.get 18))))
  (func (param i32) (result i32)
    (call $many (local.get 0) (i32.const 1) (i32.const 2) (i32.const 3) (i32.const 4) (i32.const 5) (i32.const 6)
      (i32.const 7) (f64.const 0) (f64.const 1) (f64.const 2) (f64.const 3) (f64.const 4) (f64.const 5)
      (f64.const 6) (f64.const 7) (f64.const 8) (f64.const 9) (v128.const i32x4 1 2 3 4)))
  (func (param i32) (result v128)
    (select (v128.const i32x4 5 6 7 8)
      (i32x4.add (v128.const i32x4 0 0 0 0) (v128.const i32x4 -1 -1 -1 -1)) (local.get 0)))
  (func (param i32) (result i32 i64 f32 f64 i32 i32 i64 i64)
    (local.get 0) (i64.const 1) (f32.const 2) (f64.const 3) (i32.const 4) (i32.const 5) (i64.const 6) (i64.const 7))
  (func (param i32) (result i32) (call_indirect (type $leafType) (local.get 0) (i32.const 0)))
))" };
}

/// A module whose context lives in its frame's slot (a try_table), its landing pads entered by the resume
/// sequence: the context slot's store, the landing pad's bti j, the shadow stack's pop.
constexpr auto CatchModule = std::string_view { R"((module
  (import "host" "f" (func $host (param i32)))
  (tag $e (param i32))
  (func (param i32) (throw $e (local.get 0)))
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (call 1 (local.get 0)))
      (i32.const -1))
    (block $all
      (try_table (catch_all $all) (call $host (local.get 0))))
    (i32.add (i32.const 1)))
))" };

/// The frame records of @p wat compiled under each OS ABI and execution mode, one text per compile.
[[nodiscard]] Texts moduleFramesOf(std::string_view name, std::string_view wat)
{
    using isoline::runtime::ExecutionMode;
    using machine::OperatingSystemAbi;
    auto texts = Texts {};
    auto const module = isoline::execution::testing::moduleOf(wat);
    for (auto const& [abi, abiName]: { std::pair { OperatingSystemAbi::SystemV, "SystemV" },
                                       std::pair { OperatingSystemAbi::Windows, "Windows" },
                                       std::pair { OperatingSystemAbi::Apple, "Apple" } })
        for (auto const& [mode, modeName]: { std::pair { ExecutionMode::Production, "Production" },
                                             std::pair { ExecutionMode::Deterministic, "Deterministic" } })
        {
            auto config = isoline::execution::testing::configFor(machine::Architecture::Arm64, mode, {});
            config.target.abi = abi;
            auto const code = isoline::execution::testing::compileModule(*module, config);
            REQUIRE(code.has_value());
            auto const& compiled = (*code)->compiled();
            texts.emplace_back(std::format("{} frames {} {}", name, abiName, modeName),
                               framesTextOf(compiled.frames, compiled.unwindRecords));
        }
    return texts;
}

/// Every module text the record covers: each function's bytes, then each compile's frame records.
[[nodiscard]] Texts moduleTexts()
{
    auto texts = Texts {};
    auto const frames = frameModule();
    for (auto const& [name, wat]: { std::pair<std::string_view, std::string_view> { "frames", frames },
                                    std::pair<std::string_view, std::string_view> { "catch", CatchModule } })
    {
        for (auto& [function, hex]:
             isoline::compiler::testing::functionTextsOf(wat, machine::Architecture::Arm64))
            texts.emplace_back(std::format("{} {}", name, function), std::move(hex));
        for (auto& text: moduleFramesOf(name, wat))
            texts.push_back(std::move(text));
    }
    return texts;
}

/// Checks @p texts against the recorded ones whose name starts with @p prefix, in order.
void checkAgainst(std::span<OldBytes const> old, std::string_view prefix, Texts const& texts)
{
    auto const recorded = std::ranges::to<std::vector<OldBytes>>(
        old | std::views::filter([prefix](OldBytes const& row) { return row.name.starts_with(prefix); }));
    REQUIRE(texts.size() == recorded.size());
    for (auto const& [row, text]: std::views::zip(recorded, texts))
    {
        INFO(row.name);
        CHECK(text.first == row.name);
        CHECK(text.second == row.hex);
    }
}

/// The module texts whose name starts with @p prefix.
[[nodiscard]] Texts moduleTextsOf(std::string_view prefix)
{
    auto texts = moduleTexts();
    std::erase_if(texts, [prefix](auto const& text) { return !text.first.starts_with(prefix); });
    return texts;
}

/// The old output.
[[nodiscard]] std::span<OldBytes const> oldFrames()
{
    // Not constexpr: its text takes most of the steps a constant may.
    static auto const rows = std::to_array<OldBytes>({
#include "testing/OldFrameBytes.inc"
    });
    return rows;
}

/// Every OS ABI.
constexpr auto Abis = std::to_array({ machine::OperatingSystemAbi::SystemV,
                                      machine::OperatingSystemAbi::Windows,
                                      machine::OperatingSystemAbi::Apple });

} // namespace

TEST_CASE("Arm64Frames.prologueRowsEmitTheOldBytes")
{
    // Every OS ABI's frame is a row of FrameRows.def, well formed; its prologue, body entry and out-of-line
    // section emit what prologue(), entrySlowPath() and finish() emitted, with the same frame records: per
    // layout, Entry pseudo-instruction and hardening, its branches short and relaxed, with the tail entries
    // that go on in it, and within whole functions under every OS ABI and execution mode.
    STATIC_CHECK(machine::isWellFormedFrameTable(arm64::FrameRowTable));
    for (auto const abi: Abis)
        CHECK(arm64::frameRowOf(abi).abi == abi);
    checkAgainst(oldFrames(), "prologue ", prologueTexts());
    checkAgainst(oldFrames(), "frames ", moduleTextsOf("frames "));
}

TEST_CASE("Arm64Frames.epilogueRowsEmitTheOldBytes")
{
    // The epilogue is Pseudo::Return's row, every OS ABI's: it emits what leaveFrame() emitted, per
    // hardening, layout and the bytes of stack arguments it pops, and within whole functions, a landing pad's
    // bti j and the resume sequence's shadow-stack pop among them.
    for (auto const abi: Abis)
        CHECK(arm64::frameRowOf(abi).epilogue.data()
              == arm64::expansionRowOf(arm64::Pseudo::Return).used().data());
    checkAgainst(oldFrames(), "epilogue ", epilogueTexts());
    checkAgainst(oldFrames(), "catch ", moduleTextsOf("catch "));
}

TEST_CASE("Arm64Frames.pseudoRowsEmitTheOldBytes")
{
    // The frame's other pseudo-instructions are rows: a stack parameter of each class within its load's reach
    // and past it, the context restored, constants of every synthesis rule, stack allocations.
    for (auto const pseudo: { arm64::Pseudo::Entry,
                              arm64::Pseudo::Return,
                              arm64::Pseudo::LoadIncomingGeneral,
                              arm64::Pseudo::LoadIncomingFloat,
                              arm64::Pseudo::LoadIncomingVector,
                              arm64::Pseudo::LoadVectorConstant,
                              arm64::Pseudo::RestoreInstanceContext,
                              arm64::Pseudo::MoveConstant,
                              arm64::Pseudo::AllocateStack })
    {
        INFO(std::to_underlying(pseudo));
        CHECK(arm64::hasExpansionRow(pseudo));
    }
    auto texts = loweredPseudoTexts();
    std::ranges::move(frameFreeTexts(), std::back_inserter(texts));
    checkAgainst(oldFrames(), "pseudo ", texts);
}

TEST_CASE("Arm64Frames.hardeningRowsStandWhereTheirFactsHold")
{
    // Each hardening row is in line, under one of Arm's hardening facts; a function's facts are its OS row's:
    // BTI's under its landing pads, PAC's under its signing, GCS's always, whose code tests for it as it
    // runs.
    using machine::ExpansionFact;
    STATIC_CHECK(machine::isWellFormedHardeningTable<arm64::HardeningSite>(arm64::HardeningTable));
    for (auto const& row: arm64::HardeningTable)
    {
        INFO(std::to_underlying(row.site));
        CHECK(machine::isInLine(row.steps));
        CHECK(row.when.intersects(
            machine::ExpansionFacts { ExpansionFact::ArmBti, ExpansionFact::ArmPac, ExpansionFact::ArmGcs }));
    }
    for (auto const& hardening: hardeningCases())
    {
        INFO(hardening.name);
        auto const facts = arm64::hardeningFactsOf(hardening.row);
        CHECK(facts.contains(ExpansionFact::ArmGcs));
        CHECK(facts.contains(ExpansionFact::ArmBti) == (hardening.row.pads == arm64::LandingPads::Bti));
        CHECK(facts.contains(ExpansionFact::ArmPac) == (hardening.row.signing != ReturnAddressSigning::None));
    }
}

TEST_CASE("Arm64Frames.tailCallsEmitTheOldBytes")
{
    // A tail call ends its function's frame: by layout, hardening, branch form, the stack arguments that came
    // in and go out, and what its release leaves to the callee's tail entry, with the frame records of the
    // callee's entry and of the function past it.
    // Not constexpr: its text takes most of the steps a constant may.
    auto const oldTails = std::to_array<OldBytes>({
#include "testing/OldTailCallUnitBytes.inc"
    });
    for (auto const pseudo: { arm64::Pseudo::TailCallDirect, arm64::Pseudo::TailCallDispatched })
    {
        INFO(std::to_underlying(pseudo));
        CHECK(arm64::hasExpansionRow(pseudo));
    }
    checkAgainst(oldTails, "tail ", tailCallTexts());
}

TEST_CASE("Arm64Frames.tailEntriesAreSteps")
{
    // A function's tail entries are a table of steps, one per kind (#541's L5): what a direct b enters opens
    // with a load, which no indirect branch may enter under BTI, and what a row's br enters with a call
    // target's hardening. Their bytes are the prologue record's (prologueRowsEmitTheOldBytes's "tails" cases)
    // and the module records'.
    STATIC_CHECK(arm64::TailEntryTable.size() == machine::TailEntryKinds);
    auto const signedAndPadded = arm64::hardeningFactsOf(hardeningCases().back().row);
    for (auto const& row: arm64::TailEntryTable)
        for (auto const& steps: row.steps)
        {
            INFO(std::to_underlying(row.kind));
            auto const first = std::ranges::find_if(steps.used(), [&](machine::ExpansionStep const& step) {
                return step.kind == machine::ExpansionStepKind::Instruction
                       && step.holdsUnder(signedAndPadded);
            });
            REQUIRE(first != steps.used().end());
            auto const isDispatched = row.kind == machine::TailEntryKind::Dispatched;
            CHECK(static_cast<arm64::Mnemonic>(first->form)
                  == (isDispatched ? arm64::Mnemonic::Paciasp : arm64::Mnemonic::LdrX));
            // Its steps ask nothing of the function but its hardening: the shape settled the rest.
            for (auto const& step: steps.used())
                CHECK(arm64::hardeningFactsOf(hardeningCases().back().row)
                          .containsAll(step.when.unitedWith(step.unless)));
        }
}

TEST_CASE("Arm64Frames.exceptionsEmitTheOldBytes")
{
    // A throw's exit and the resume sequence it goes to, and a landing pad's opening, under each hardening.
    constexpr auto OldExceptions = std::to_array<OldBytes>({
#include "testing/OldExceptionUnitBytes.inc"
    });
    CHECK(arm64::hasExpansionRow(arm64::Pseudo::ThrowExit));
    checkAgainst(OldExceptions, "exception ", exceptionTexts());
}

TEST_CASE("Arm64Frames.tailEntriesKeepWhatTheirShapeSettles")
{
    using arm64::TailEntryShape;
    using arm64::TailEntrySteps;
    using machine::ExpansionFact;
    using machine::ExpansionFacts;
    // A step under a settled fact goes with it, and one without stays; so does the loop it was alone in.
    using namespace machine::expansion;
    constexpr auto Steps = std::to_array({
        forEach(machine::ExpansionIteration::SavedRegisters),
        when(ExpansionFacts { ExpansionFact::ChargesFrame }, instruction(1, { element() })),
        endForEach(),
        instruction(2, {}),
        unless(ExpansionFacts { ExpansionFact::AccountsFrame }, instruction(3, {})),
    });
    // The kinds and forms of what is left, in order: 0 for a loop's start and end.
    auto const formsOf = [](TailEntrySteps const& steps) {
        auto forms = std::vector<uint16_t> {};
        for (auto const& step: steps.used())
        {
            CHECK(step.when.unitedWith(step.unless).empty());
            forms.push_back(step.form);
        }
        return forms;
    };
    CHECK(formsOf(TailEntrySteps { Steps, TailEntryShape::FusedCharge })
          == std::vector<uint16_t> { 0, 1, 0, 2 });
    CHECK(formsOf(TailEntrySteps { Steps, TailEntryShape::FusedCheck }) == std::vector<uint16_t> { 2 });
    CHECK(formsOf(TailEntrySteps { Steps, TailEntryShape::Alone }) == std::vector<uint16_t> { 2, 3 });
}

TEST_CASE("Arm64Frames.callsRetakeWhatTheirCalleePopped")
{
    // The stack arguments a direct call's callee popped are taken back by immediates up to 16 MiB, and past
    // them by w17: movz and movk of the bytes' halfwords, then sub sp, sp, w17, uxtw.
    auto const textOf = [](int64_t popped) {
        auto harness = FrameHarness { layoutCases().front().frame,
                                      hardeningCases().front().row,
                                      EntryCase { .name = {}, .entry = { 0, 0, 0 } },
                                      arm64::BranchForm::Short };
        auto operands = std::vector<MachineOperand>(arm64::pseudoRows::DirectLayout.size(), immediate(0));
        operands.push_back(immediate(popped));
        return harness.callTextOf(arm64::Pseudo::CallDirect, operands);
    };
    constexpr auto Wide = std::string_view { "11ac88527124a072ff4331cb" };
    CHECK(textOf(0x123'4560).contains(Wide));
    // sub sp, sp, #0xFFF, lsl #12; sub sp, sp, #0xFF0.
    auto const atTheReach = textOf(0xFF'FFF0);
    CHECK(atTheReach.contains("ffff7fd1ffc33fd1"));
    CHECK_FALSE(atTheReach.contains("ff4331cb"));
}

TEST_CASE("Arm64Frames.functionsWithoutAnEntryPollNothing")
{
    // What opens a function is its Entry's operands: one without a block has none, as one whose block does
    // not start with it, and both build the same frame.
    auto const frame = layoutCases().front().frame;
    auto const hardening = hardeningCases().front().row;
    auto const prologue = [](auto& lowering, auto& assembler) {
        lowering.prologue(assembler);
    };
    auto withoutEntry =
        FrameHarness { frame, hardening, EntryCase { .name = {}, .entry = {} }, arm64::BranchForm::Short };

    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const function = machine::MachineFunction { memory,
                                                     machine::ContextReload::None,
                                                     machine::ContextSlot::None,
                                                     isoline::compiler::SpeculationBarrier::None,
                                                     isoline::compiler::RowContextEntry::SameInstanceKept };
    REQUIRE(function.blockCount() == 0);
    auto buffer = machine::CodeBuffer { memory };
    auto const labels = machine::ModuleLabels { .trapExit = buffer.createLabel() };
    auto lowering = arm64::FunctionLowering { function, frame, labels, hardening, memory };
    auto inner = arm64::BufferAssembler { buffer, {}, memory };
    auto const forms = std::vector(std::size_t { 8 }, arm64::BranchForm::Short);
    auto assembler = arm64::FarBranchAssembler { inner, forms, nullptr };
    prologue(lowering, assembler);
    lowering.finish(assembler);
    buffer.bind(labels.trapExit);
    REQUIRE(buffer.resolve().has_value());
    CHECK(isoline::compiler::testing::hexOfBytes(std::as_bytes(buffer.bytes())) + " "
              + framesTextOf(buffer.frames(), buffer.unwindRecords())
          == withoutEntry.textOf(prologue));
}
