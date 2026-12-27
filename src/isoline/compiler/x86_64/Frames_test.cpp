// SPDX-License-Identifier: Apache-2.0
// x86-64's frames as post-allocation steps (#541's L3, x86_64/FrameRows.def): the prologue and the epilogue
// of every OS ABI, and the hardening they carry, against the bytes and frame records their C++ (enterFrame(),
// leaveFrame(), entrySlowPath(), the pre-frame range's records in finish()) emitted before they became steps.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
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

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/Frames.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/testing/OldModuleBytes.hpp>
#include <isoline/compiler/x86_64/ExpansionRows.hpp>
#include <isoline/compiler/x86_64/FrameRows.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace
{

namespace machine = isoline::compiler::machine;
namespace x64 = isoline::compiler::x86_64;
using machine::FrameLayout;
using machine::MachineOperand;
using x64::Gpr;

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

/// The conventions of a module compiled for @p host.
[[nodiscard]] x64::CallConventions conventionsOf(machine::ConventionRow const& host)
{
    return x64::CallConventions { .internal = x64::WasmInternalConvention,
                                  .host = host,
                                  .floats = x64::AllocatableFloat };
}

/// One frame of the harness cases: its name and layout.
struct LayoutCase
{
    std::string_view name; ///< How the record names it.
    FrameLayout frame;     ///< Its layout.
};

/// The layouts the harness cases cover: no body, small ones, saves with and without the context slot, a
/// frame past a page, at a page's edge, and one past INT32_MAX.
[[nodiscard]] std::vector<LayoutCase> layoutCases()
{
    auto const saved = [](std::initializer_list<Gpr> registers) {
        auto set = machine::RegisterSet {};
        for (auto const reg: registers)
            set = set.with(x64::physical(reg));
        return set;
    };
    return {
        { .name = "empty", .frame = FrameLayout { .totalBytes = 16 } },
        { .name = "small", .frame = FrameLayout { .totalBytes = 64 } },
        { .name = "imm32", .frame = FrameLayout { .totalBytes = 16 + 512 } },
        { .name = "saves",
          .frame = FrameLayout { .totalBytes = 48, .calleeSaved = saved({ Gpr::Rbx, Gpr::R12 }) } },
        { .name = "context",
          .frame =
              FrameLayout { .totalBytes = 64, .calleeSaved = saved({ Gpr::Rbx }), .contextSlotBytes = 8 } },
        { .name = "pages", .frame = FrameLayout { .totalBytes = 16 + (3 * x64::ProbePageBytes) + 32 } },
        { .name = "page", .frame = FrameLayout { .totalBytes = 16 + x64::ProbePageBytes } },
        { .name = "edge", .frame = FrameLayout { .totalBytes = 16 + x64::ProbePageBytes - 200 } },
        { .name = "page rest", .frame = FrameLayout { .totalBytes = 16 + (2 * x64::ProbePageBytes) - 16 } },
        { .name = "huge",
          .frame = FrameLayout { .totalBytes = 16 + (uint64_t { 3 } << 30U),
                                 .calleeSaved = saved({ Gpr::Rbx }) } },
    };
}

/// One Entry pseudo-instruction of the harness cases: its name and operands (the poll, the frame, the cost);
/// none for a function without one.
struct EntryCase
{
    std::string_view name;                       ///< How the record names it.
    std::optional<std::array<int64_t, 3>> entry; ///< Its operands.
};

[[nodiscard]] std::vector<EntryCase> entryCases()
{
    constexpr auto Charge = int64_t { std::to_underlying(x64::EntryFrame::Charge) };
    constexpr auto Check = int64_t { std::to_underlying(x64::EntryFrame::Check) };
    return {
        { .name = "none", .entry = std::nullopt },
        { .name = "nothing", .entry = std::array<int64_t, 3> { 0, 0, 0 } },
        { .name = "poll charge", .entry = std::array<int64_t, 3> { 1, Charge, 5 } },
        { .name = "charge imm32", .entry = std::array<int64_t, 3> { 0, Charge, 300 } },
        { .name = "check", .entry = std::array<int64_t, 3> { 0, Check, 7 } },
        { .name = "poll check wide", .entry = std::array<int64_t, 3> { 1, Check, int64_t { 1 } << 33U } },
        { .name = "charge wide", .entry = std::array<int64_t, 3> { 0, Charge, int64_t { 1 } << 33U } },
    };
}

/// A function's emitter over a buffer of its own, with no instruction but its Entry, if any.
struct FrameHarness
{
    FrameHarness(FrameLayout frame, x64::CallConventions conventions):
        frame { frame }, conventions { conventions }
    {
    }

    std::pmr::monotonic_buffer_resource memory {};
    machine::MachineFunction function { memory };
    machine::BlockId block = function.createBlock(machine::Hotness::Normal);
    FrameLayout frame;
    x64::CallConventions conventions;
    machine::CodeBuffer buffer { memory };
    std::vector<machine::CodeLabel> blockLabels { buffer.createLabel() };
    std::vector<machine::CodeLabel> functions { buffer.createLabel() };
    machine::ModuleLabels labels { .functions = functions, .trapExit = buffer.createLabel() };
    x64::Assembler assembler { buffer, blockLabels, nullptr };
    x64::FunctionEmitter emitter { assembler, function, frame, conventions, labels, memory };

    /// Finishes the function (its out-of-line paths and exits), binds the trap exit, and resolves.
    void finish()
    {
        auto const cancellation = isoline::compiler::CompileCancellation {};
        auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
        auto poll = isoline::compiler::CancellationPoll { interruption };
        REQUIRE(emitter.finish(poll).has_value());
        buffer.bind(labels.trapExit);
        REQUIRE_FALSE(assembler.failure().has_value());
        REQUIRE(buffer.resolve().has_value());
    }

    /// Its bytes as hex, then its frame records.
    [[nodiscard]] std::string text() const
    {
        return isoline::compiler::testing::hexOfBytes(std::as_bytes(buffer.bytes())) + " "
               + framesTextOf(buffer.frames(), buffer.unwindRecords());
    }
};

/// The host conventions the harness cases cover, by name.
[[nodiscard]] auto hostCases()
{
    return std::to_array<std::pair<std::string_view, machine::ConventionRow const*>>(
        { { "SystemV", &x64::SystemVConvention }, { "Windows", &x64::Windows64Convention } });
}

/// Each prologue of the harness cases (enterFrame()), its out-of-line paths and exits after it: by host,
/// layout and entry.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> prologueTexts()
{
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& [hostName, host]: hostCases())
        for (auto const& layout: layoutCases())
            for (auto const& entry: entryCases())
            {
                auto harness = FrameHarness { layout.frame, conventionsOf(*host) };
                if (entry.entry)
                {
                    auto const operands = std::array { x64::immediate((*entry.entry)[0]),
                                                       x64::immediate((*entry.entry)[1]),
                                                       x64::immediate((*entry.entry)[2]) };
                    std::ignore =
                        harness.function.append(harness.block, x64::opcodeOf(x64::Pseudo::Entry), operands);
                }
                x64::enterFrame(harness.emitter);
                harness.finish();
                texts.emplace_back(std::format("prologue {} {} {}", hostName, layout.name, entry.name),
                                   harness.text());
            }
    return texts;
}

/// Each epilogue of the harness cases (leaveFrame()): by layout and the bytes its ret pops.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> epilogueTexts()
{
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& layout: layoutCases())
        for (auto const popped: { uint32_t { 0 }, uint32_t { 16 }, uint32_t { 48 } })
        {
            auto harness = FrameHarness { layout.frame, conventionsOf(x64::SystemVConvention) };
            x64::leaveFrame(harness.emitter, popped);
            harness.finish();
            texts.emplace_back(std::format("epilogue {} {}", layout.name, popped), harness.text());
        }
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
/// sequence: the context slot's push, the landing pad's endbr64, the shadow stack's pop.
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
[[nodiscard]] std::vector<std::pair<std::string, std::string>> moduleFramesOf(std::string_view name,
                                                                              std::string_view wat)
{
    using isoline::runtime::ExecutionMode;
    using machine::OperatingSystemAbi;
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    auto const module = isoline::execution::testing::moduleOf(wat);
    for (auto const& [abi, abiName]: { std::pair { OperatingSystemAbi::SystemV, "SystemV" },
                                       std::pair { OperatingSystemAbi::Windows, "Windows" },
                                       std::pair { OperatingSystemAbi::Apple, "Apple" } })
        for (auto const& [mode, modeName]: { std::pair { ExecutionMode::Production, "Production" },
                                             std::pair { ExecutionMode::Deterministic, "Deterministic" } })
        {
            auto config = isoline::execution::testing::configFor(machine::Architecture::X64, mode, {});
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
[[nodiscard]] std::vector<std::pair<std::string, std::string>> moduleTexts()
{
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    auto const frames = frameModule();
    for (auto const& [name, wat]: { std::pair<std::string_view, std::string_view> { "frames", frames },
                                    std::pair<std::string_view, std::string_view> { "catch", CatchModule } })
    {
        for (auto& [function, hex]:
             isoline::compiler::testing::functionTextsOf(wat, machine::Architecture::X64))
            texts.emplace_back(std::format("{} {}", name, function), std::move(hex));
        for (auto& text: moduleFramesOf(name, wat))
            texts.push_back(std::move(text));
    }
    return texts;
}

/// What of a recorded text is compared: all of it, or its bytes alone (an epilogue's, which makes no record:
/// the harness's frame records were the old finish()'s, which opened the pre-frame range of every function).
enum class Compared : uint8_t
{
    All,
    Bytes,
};

/// @return The part of @p text that @p compared compares.
[[nodiscard]] std::string_view comparedOf(std::string_view text, Compared compared)
{
    return compared == Compared::All ? text : text.substr(0, text.find(' '));
}

/// Checks @p texts against the recorded @p old ones whose name starts with @p prefix, in order.
void checkAgainst(std::span<OldBytes const> old,
                  std::string_view prefix,
                  std::vector<std::pair<std::string, std::string>> const& texts,
                  Compared compared = Compared::All)
{
    auto const recorded =
        old | std::views::filter([prefix](OldBytes const& row) { return row.name.starts_with(prefix); })
        | std::ranges::to<std::vector<OldBytes>>();
    REQUIRE(texts.size() == recorded.size());
    for (auto const& [row, text]: std::views::zip(recorded, texts))
    {
        INFO(row.name);
        CHECK(text.first == row.name);
        CHECK(comparedOf(text.second, compared) == comparedOf(row.hex, compared));
    }
}

/// The frame records of the old output.
constexpr auto Old = std::to_array<OldBytes>({
#include "testing/OldFrameBytes.inc"
});

} // namespace

TEST_CASE("X86_64Frames.prologueRowsEmitTheOldBytes")
{
    // Every OS ABI's frame is a row of FrameRows.def, well formed, the prologue Prologue and BodyEntry after
    // the frame's record and the FunctionEntry site's hardening; it emits what enterFrame(), entrySlowPath()
    // and finish()'s pre-frame records emitted, with the same frame records: per host convention, layout and
    // Entry pseudo-instruction, and within whole functions under every OS ABI and execution mode.
    STATIC_CHECK(machine::isWellFormedFrameTable(x64::FrameRowTable));
    STATIC_CHECK(machine::isWellFormedHardeningTable<x64::HardeningSite>(x64::HardeningTable));
    for (auto const abi: { machine::OperatingSystemAbi::SystemV,
                           machine::OperatingSystemAbi::Windows,
                           machine::OperatingSystemAbi::Apple })
    {
        auto const& row = x64::frameRowOf(abi);
        CHECK(row.abi == abi);
        CHECK(row.prologue.size() <= machine::MaxExpansionSteps);
        CHECK(machine::isWellFormedExpansion(row.prologue) == machine::ExpansionWellFormedness::Ok);
        CHECK(machine::isWellFormedExpansion(row.bodyEntry) == machine::ExpansionWellFormedness::Ok);
    }
    checkAgainst(Old, "prologue ", prologueTexts());
    checkAgainst(Old, "frames ", [] {
        auto texts = moduleTexts();
        std::erase_if(texts, [](auto const& text) { return !text.first.starts_with("frames "); });
        return texts;
    }());
}

TEST_CASE("X86_64Frames.epilogueRowsEmitTheOldBytes")
{
    // The epilogue is Pseudo::Return's row, every OS ABI's: it emits what leaveFrame() emitted, per layout
    // and the bytes its ret pops, and within whole functions under every OS ABI and execution mode, a landing
    // pad's endbr64 and the resume sequence's shadow-stack pop (the hardening rows) among them.
    for (auto const abi: { machine::OperatingSystemAbi::SystemV,
                           machine::OperatingSystemAbi::Windows,
                           machine::OperatingSystemAbi::Apple })
        CHECK(x64::frameRowOf(abi).epilogue.data() == x64::expansionRowOf(x64::Pseudo::Return).used().data());
    checkAgainst(Old, "epilogue ", epilogueTexts(), Compared::Bytes);
    checkAgainst(Old, "catch ", [] {
        auto texts = moduleTexts();
        std::erase_if(texts, [](auto const& text) { return !text.first.starts_with("catch "); });
        return texts;
    }());
}

TEST_CASE("X86_64Frames.hardeningRowsStandWhereTheirFactsHold")
{
    // Each hardening row is Intel CET's, in line and under IntelCet, which every x86-64 function holds (its
    // code is CET's: endbr64 a NOP, the pop a test, where CET is off); the byte records above hold it on.
    // Off, the prologue's spliced endbr64 is the one step its walk leaves out, and no landing pad or resume
    // sequence emits the rows (each is spliced under its row's facts, frameRows::under()).
    for (auto const& row: x64::HardeningTable)
    {
        INFO(std::to_underlying(row.site));
        CHECK(row.when == machine::ExpansionFacts { machine::ExpansionFact::IntelCet });
        CHECK(machine::isInLine(row.steps));
    }
    // Each sequence splices its site's row under that row's facts, FrameRows.def's Facts column: a row moved
    // under another fact moves the emitted code with it.
    struct Splice
    {
        x64::HardeningSite site;                          ///< The row's site.
        std::span<machine::ExpansionStep const> sequence; ///< The sequence it is spliced into.
        std::size_t offset;                               ///< Where its steps start there.
    };
    for (auto const& [site, sequence, offset]: std::to_array<Splice>({
             { x64::HardeningSite::FunctionEntry,
               x64::frameRows::PrologueSequence,
               x64::frameRows::PrologueRecordSteps.size() },
             { x64::HardeningSite::LandingPad, x64::frameRows::LandingPadSequence, 0 },
             { x64::HardeningSite::ResumePop,
               x64::frameRows::ResumeSequence,
               x64::frameRows::ResumeTestSteps.size() },
         }))
    {
        INFO(std::to_underlying(site));
        auto const& row = x64::HardeningTable[std::to_underlying(site)];
        REQUIRE(offset + row.steps.size() <= sequence.size());
        for (auto const index: std::views::iota(std::size_t { 0 }, row.steps.size()))
        {
            CHECK(sequence[offset + index].form == row.steps[index].form);
            CHECK(sequence[offset + index].when == row.steps[index].when.unitedWith(row.when));
        }
    }
    auto const prologue = x64::frameRowOf(machine::OperatingSystemAbi::SystemV).prologue;
    REQUIRE(prologue.size() >= 2);
    CHECK(prologue[0].kind == machine::ExpansionStepKind::Record);
    CHECK(prologue[1].form == std::to_underlying(x64::Mnemonic::Endbr64));
    auto const formsUnder = [&](machine::ExpansionFacts facts) {
        auto forms = std::vector<uint16_t> {};
        machine::runExpansion(
            prologue,
            facts,
            [](machine::ExpansionIteration) { return std::size_t { 0 }; },
            [&](machine::ExpansionStep const& step, std::optional<machine::ExpansionElement> const&) {
                if (step.kind == machine::ExpansionStepKind::Instruction)
                    forms.push_back(step.form);
            });
        return forms;
    };
    auto const on = formsUnder(machine::ExpansionFacts { machine::ExpansionFact::IntelCet });
    auto const off = formsUnder(machine::ExpansionFacts {});
    REQUIRE(on.size() == off.size() + 1);
    CHECK(on.front() == std::to_underlying(x64::Mnemonic::Endbr64));
    CHECK(std::ranges::equal(std::span { on }.subspan(1), off));
}

TEST_CASE("X86_64Frames.whatLiesBelowAFrameIsBounded")
{
    // A prologue computes what lies below its frame (a poll's slow path, a call's return address) only where
    // its allocation's rest lies within MostBelowFrame of a page: that holds it under every host convention
    // and allocatable Float file.
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const* host: { &x64::SystemVConvention, &x64::Windows64Convention })
        for (auto const floats:
             { std::span<machine::PhysicalRegister const> { x64::AllocatableFloat },
               std::span<machine::PhysicalRegister const> { x64::AllocatableFloatWithUpper } })
        {
            auto const conventions = x64::CallConventions { .internal = x64::WasmInternalConvention,
                                                            .host = *host,
                                                            .floats = floats };
            CHECK(x64::pollPathBytes(conventions, memory) + 8 <= x64::MostBelowFrame);
        }
}

TEST_CASE("X86_64Frames.frameCost", "[.perf]")
{
    // What a function's frame costs to emit: the prologue (the entry poll and charge), one return's epilogue
    // and the prologue's sections, for many functions in a row; run under a profiler or an instruction count.
    auto const entry = std::array { x64::immediate(1),
                                    x64::immediate(std::to_underlying(x64::EntryFrame::Charge)),
                                    x64::immediate(5) };
    for ([[maybe_unused]] auto const batch: std::views::iota(0, 40))
    {
        auto harness =
            FrameHarness { FrameLayout { .totalBytes = 64,
                                         .calleeSaved =
                                             machine::RegisterSet::of({ x64::physical(Gpr::Rbx) }) },
                           conventionsOf(x64::SystemVConvention) };
        std::ignore = harness.function.append(harness.block, x64::opcodeOf(x64::Pseudo::Entry), entry);
        for ([[maybe_unused]] auto const function: std::views::iota(0, 1000))
        {
            auto emitter = x64::FunctionEmitter { harness.assembler,   harness.function, harness.frame,
                                                  harness.conventions, harness.labels,   harness.memory };
            x64::enterFrame(emitter);
            x64::leaveFrame(emitter, 0);
            auto const cancellation = isoline::compiler::CompileCancellation {};
            auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
            auto poll = isoline::compiler::CancellationPoll { interruption };
            REQUIRE(emitter.finish(poll).has_value());
        }
    }
}
