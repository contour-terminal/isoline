// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory_resource>
#include <new>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/WindowsUnwind.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/testing/StackReplay.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/compiler/x86_64/testing/CanonicalEpilogue.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace x64 = isoline::compiler::x86_64;

using isoline::compiler::CompiledCode;
using isoline::compiler::frameBodyBytes;
using isoline::compiler::FrameDescription;
using isoline::compiler::UnwindOperation;
using isoline::compiler::UnwindRecord;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::testing::prologueStackBytes;
using isoline::execution::testing::configFor;
using isoline::execution::testing::moduleOf;
using isoline::runtime::ExecutionMode;

namespace
{

/// Functions that keep integers live across a call (so they save rbx, r12 and r13), floats live across one
/// (the internal convention keeps none), a frame past a page (a probe loop), a loop, a switch; every one
/// returns.
[[nodiscard]] std::string framesModule()
{
    auto text = std::string { "(module\n (memory 1)\n (func $id (param i64) (result i64) local.get 0)\n"
                              " (func $saves (param $a i64) (result i64)\n" };
    for (auto const index: std::views::iota(0, 8))
        text += std::format("  (local $i{0} i64)\n", index);
    for (auto const index: std::views::iota(0, 8))
        text +=
            std::format("  (local.set $i{0} (i64.mul (local.get $a) (i64.const {1})))\n", index, index + 3);
    text += "  (local.set $a (call $id (local.get $a)))\n  (local.get $a)\n";
    for (auto const index: std::views::iota(0, 8))
        text += std::format("  (local.get $i{}) i64.add\n", index);
    text += " )\n (func $large (param $a i64) (result i64)\n";
    // More values live across the call than the registers hold: a frame past a page of spill slots.
    for (auto const index: std::views::iota(0, 600))
        text += std::format("  (local $l{0} i64)\n", index);
    for (auto const index: std::views::iota(0, 600))
        text += std::format("  (local.set $l{0} (i64.add (local.get $a) (i64.const {0})))\n", index);
    text += "  (local.set $a (call $id (local.get $a)))\n  (local.get $a)\n";
    for (auto const index: std::views::iota(0, 600))
        text += std::format("  (local.get $l{}) i64.add\n", index);
    text += " )\n (func $loop (param i32) (result i32) (local i32)\n"
            "  (loop $l (local.set 1 (i32.add (local.get 1) (local.get 0)))\n"
            "   (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))\n  (local.get 1))\n"
            " (func $switch (param i32) (result i32)\n"
            "  (block $c (block $b (block $a (br_table $a $b $c (local.get 0)))\n"
            "   (return (i32.const 10))) (return (i32.const 20))) (i32.const 30)))\n";
    return text;
}

/// A compile of @p wat for x86-64, on any host, in @p mode under @p abi.
[[nodiscard]] CompiledCode compiled(std::string_view wat, ExecutionMode mode, OperatingSystemAbi abi)
{
    auto config = configFor(isoline::compiler::machine::Architecture::X64, mode, {});
    config.target.abi = abi;
    auto const target = x64::X64Target::create(config.target);
    REQUIRE(target.has_value());
    auto arena = isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto code = isoline::compiler::Compiler { config, *target, arena, cancellation }.compile(*moduleOf(wat));
    REQUIRE(code.has_value());
    return std::move(*code);
}

/// The bytes the assembler gives one instruction.
template <typename Emit>
[[nodiscard]] std::vector<uint8_t> encoded(Emit const& emit)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { memory };
    auto assembler = x64::Assembler { buffer, {}, nullptr };
    emit(assembler);
    REQUIRE_FALSE(assembler.failure().has_value());
    return { buffer.bytes().begin(), buffer.bytes().end() };
}

/// The canonical instruction of @p record, as x86-64 encodes it.
[[nodiscard]] std::vector<uint8_t> instructionOf(UnwindRecord const& record)
{
    auto const gpr = [](uint8_t number) {
        return x64::physicalOperand(static_cast<x64::Gpr>(number));
    };
    switch (record.operation)
    {
        case UnwindOperation::PushNonvolatile:
            return encoded([&](x64::Assembler& assembler) {
                assembler.emit(x64::Mnemonic::Push64R, { gpr(record.registerNumber) });
            });
        case UnwindOperation::SetFramePointer:
            return encoded([&](x64::Assembler& assembler) {
                if (record.size == 0)
                    assembler.emit(x64::Mnemonic::Mov64RR, { gpr(record.registerNumber), gpr(4) });
                else
                    assembler.emit(x64::Mnemonic::Lea64RM,
                                   { gpr(record.registerNumber), x64::at(x64::Gpr::Rsp, record.size) });
            });
        case UnwindOperation::AllocateSmall:
        case UnwindOperation::AllocateLarge:
            // One sub, whatever the size: a probe loop before it walks a register, never rsp (these
            // modules' frames stay below INT32_MAX, past which the sub takes a register).
            REQUIRE(record.size <= uint32_t { std::numeric_limits<int32_t>::max() });
            return encoded([&](x64::Assembler& assembler) {
                assembler.emit(x64::Mnemonic::Sub64RI, { gpr(4), x64::immediate(record.size) });
            });
        case UnwindOperation::SaveXmm128:
            return encoded([&](x64::Assembler& assembler) {
                assembler.emit(x64::Mnemonic::MovapsMR,
                               { x64::at(x64::Gpr::Rsp, record.size),
                                 x64::physicalOperand(static_cast<x64::Xmm>(record.registerNumber)) });
            });
        default: FAIL("an arm64 operation in x86-64 code"); return {};
    }
}

/// Checks that @p code's frames are code ranges as CompiledCode::frames says: sorted, disjoint, none empty,
/// and together exactly the code from the leading pad to the unwind table's pad (or the end), no byte of it
/// in none.
void checkRangesCoverTheCode(CompiledCode const& code)
{
    REQUIRE_FALSE(code.frames.empty());
    auto end = uint64_t { isoline::compiler::LeadingPadBytes };
    for (auto const [index, frame]: core::views::enumerate(code.frames))
    {
        CAPTURE(index, frame.functionOffset, frame.functionBytes);
        CHECK(frame.functionOffset == end);
        CHECK(frame.functionBytes != 0);
        end = uint64_t { frame.functionOffset } + frame.functionBytes;
    }
    if (code.unwindTableBytes == 0)
    {
        CHECK(end == code.code.size());
        return;
    }
    // Only the zeros that align the table lie between the last range and it.
    REQUIRE(end <= code.unwindTableOffset);
    CHECK(code.unwindTableOffset - end < isoline::compiler::UnwindTableAlignment);
    CHECK(std::ranges::all_of(std::span { code.code }.subspan(end, code.unwindTableOffset - end),
                              [](std::byte value) { return value == std::byte { 0 }; }));
}

/// Checks every frame of @p code: in order, covering every entry; its records replaying to the bytes its
/// prologue emitted; its epilogue canonical; a range entered with its frame built describing the frame it
/// is entered with.
void checkFrames(CompiledCode const& code)
{
    auto const bytes = std::span { reinterpret_cast<uint8_t const*>(code.code.data()), code.code.size() };
    auto starts = std::vector<uint32_t> {};
    auto end = uint64_t { 0 };
    auto records = uint32_t { 0 };
    for (auto const [index, frame]: core::views::enumerate(code.frames))
    {
        CAPTURE(index, frame.functionOffset, frame.functionBytes);
        REQUIRE(frame.functionOffset >= end);
        REQUIRE(frame.functionBytes != 0);
        end = uint64_t { frame.functionOffset } + frame.functionBytes;
        REQUIRE(end <= code.code.size());
        CHECK(frame.firstRecord == records);
        records += frame.recordCount;
        REQUIRE(records <= code.unwindRecords.size());
        starts.push_back(frame.functionOffset);
        auto const own = std::span { code.unwindRecords }.subspan(frame.firstRecord, frame.recordCount);
        for (auto const& record: own)
            CHECK(record.function == static_cast<uint32_t>(index));
        REQUIRE_FALSE(own.empty());
        CHECK(frame.prologueBytes == own.back().prologueOffset);
        if (frame.prologueBytes == 0)
        {
            // Entered built (the FunctionEntry poll's slow path): rbp pushed and established, as the function
            // whose range ends where it starts left it.
            REQUIRE(index > 0);
            CHECK(code.frames[static_cast<std::size_t>(index) - 1].functionOffset
                      + code.frames[static_cast<std::size_t>(index) - 1].functionBytes
                  == frame.functionOffset);
            REQUIRE(own.size() == 2);
            CHECK(own[0].operation == UnwindOperation::PushNonvolatile);
            CHECK(own[1].operation == UnwindOperation::SetFramePointer);
            CHECK((own[1].registerNumber == 5 && own[1].size == 0));
            continue;
        }
        auto const function = bytes.subspan(frame.functionOffset, frame.functionBytes);
        for (auto const& record: own)
        {
            CAPTURE(record.prologueOffset,
                    std::to_underlying(record.operation),
                    record.registerNumber,
                    record.size);
            auto const instruction = instructionOf(record);
            REQUIRE(record.prologueOffset >= instruction.size());
            CHECK(std::ranges::equal(
                function.subspan(record.prologueOffset - instruction.size(), instruction.size()),
                instruction));
            if (record.size > x64::ProbePageBytes)
            {
                // The probe loop before it walks rax a page at a time and leaves rsp alone, so the unwinder
                // finds rsp where the pushes left it anywhere in the loop.
                auto const prologue = function.first(record.prologueOffset);
                auto const page = [&](x64::Gpr reg) {
                    return encoded([&](x64::Assembler& assembler) {
                        assembler.emit(x64::Mnemonic::Sub64RI,
                                       { x64::physicalOperand(reg),
                                         x64::immediate(static_cast<int64_t>(x64::ProbePageBytes)) });
                    });
                };
                CHECK(std::ranges::search(prologue, page(x64::Gpr::Rsp)).empty());
                CHECK_FALSE(std::ranges::search(prologue, page(x64::Gpr::Rax)).empty());
            }
        }
        // Every frame of these modules returns, through the canonical epilogue only.
        CHECK_FALSE(std::ranges::search(function, x64::testing::canonicalEpilogueOf(own)).empty());
    }
    CHECK(records == code.unwindRecords.size());
    for (auto const entry: code.functionOffsets)
        CHECK(std::ranges::contains(starts, entry));
    for (auto const entry: code.adapterOffsets)
        CHECK(std::ranges::contains(starts, entry));
    CHECK(std::ranges::contains(starts, code.trampolineOffset));
}

} // namespace

TEST_CASE("FrameDescription.x86PrologueMatchesRecords")
{
    // Every compiled function, its entry poll's slow path, the trampoline and every adapter, for both host
    // conventions and both modes (Deterministic's entries poll): the records replay to the bytes the prologue
    // emitted, every epilogue is the canonical one, and a Windows target's table is the encoding of its
    // frames, right after the code; a System V one carries none.
    auto const text = framesModule();
    auto sawLarge = false;
    auto sawSaves = false;
    auto sawBuilt = false;
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        {
            CAPTURE(std::to_underlying(abi), std::to_underlying(mode));
            auto const code = compiled(text, mode, abi);
            checkRangesCoverTheCode(code);
            checkFrames(code);
            CHECK(code.callTargets == std::vector<uint32_t> { code.trampolineOffset });
            for (auto const& record: code.unwindRecords)
            {
                sawLarge = sawLarge || record.size > x64::ProbePageBytes;
                sawSaves =
                    sawSaves
                    || (record.operation == UnwindOperation::PushNonvolatile && record.registerNumber == 3);
            }
            sawBuilt = sawBuilt || std::ranges::any_of(code.frames, [](FrameDescription const& frame) {
                           return frame.prologueBytes == 0;
                       });
            if (abi == OperatingSystemAbi::SystemV)
            {
                CHECK(code.unwindTableBytes == 0);
                CHECK(code.unwindTableOffset == 0);
                continue;
            }
            REQUIRE(code.unwindTableBytes != 0);
            CHECK(code.unwindTableOffset % isoline::compiler::UnwindTableAlignment == 0);
            CHECK(uint64_t { code.unwindTableOffset } + code.unwindTableBytes == code.code.size());
            auto const table =
                isoline::compiler::encodeWindowsUnwindInfo(isoline::platform::Architecture::X64,
                                                           code.frames,
                                                           code.unwindRecords,
                                                           code.unwindTableOffset);
            CHECK(std::ranges::equal(std::span { code.code }.subspan(code.unwindTableOffset), table));
        }
    // The module reaches every shape the prologues take.
    CHECK(sawLarge);
    CHECK(sawSaves);
    CHECK(sawBuilt);
}

TEST_CASE("FrameDescription.rangesAreSortedDisjointAndCoverTheCode")
{
    // CompiledCode::frames are code ranges, not one per function: sorted, disjoint, and together the whole
    // code but its pads (P8's validator checks exactly this). The edges: a module without a function (the
    // trampoline right after the leading pad), and one whose pad before the trampoline lies in the last
    // function's last range.
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        for (auto const* const wat: { "(module)",
                                      "(module (func (result i32) (i32.const 1)))",
                                      "(module (func) (func (param i64) (result i64) (local.get 0)))" })
        {
            CAPTURE(std::to_underlying(abi), wat);
            checkRangesCoverTheCode(compiled(wat, ExecutionMode::Production, abi));
            checkRangesCoverTheCode(compiled(wat, ExecutionMode::Deterministic, abi));
        }
}

TEST_CASE("FrameDescription.x86BodyBytesAreTheLoweredFrames")
{
    // The unwinder resumes a landing pad at the stack pointer frameBodyBytes() replays a frame's records to:
    // for lowered frames, one with rbx, r12 and r13 pushed below the frame pointer and one past a page, it
    // is the body the allocator laid out (the frame below the return address and the saved rbp), the pushes
    // included; and the records' whole stack movement (every UnwindStackEffectTable row they use, rbp's push
    // before the frame pointer too) is the frame below the return address.
    auto const bytes = isoline::text::compileText(framesModule(), isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto pushes = std::size_t { 0 };
    auto largest = uint64_t { 0 };
    for (auto const codeIndex: { uint32_t { 1 }, uint32_t { 2 } }) // $saves, $large
    {
        CAPTURE(codeIndex);
        auto selected = x64::testing::selectOf(*bytes, { .translation = { .codeIndex = codeIndex } });
        auto const encoding = x64::testing::encodingOf(*selected);
        REQUIRE_FALSE(encoding.frames.empty());
        auto const& range = encoding.frames.front();
        auto const records =
            std::span { encoding.unwindRecords }.subspan(range.firstRecord, range.recordCount);
        auto const& frame = encoding.frame;
        CAPTURE(frame.totalBytes,
                frame.calleeSaved.countIn(isoline::compiler::machine::RegisterClass::General));
        CHECK(frameBodyBytes(records) == frame.totalBytes - 16);
        CHECK(prologueStackBytes(records) == frame.totalBytes - 8);
        // The pushes below the frame pointer: every PushNonvolatile but rbp's.
        pushes = std::max(
            pushes, static_cast<std::size_t>(std::ranges::count_if(records, [](UnwindRecord const& record) {
                return record.operation == UnwindOperation::PushNonvolatile && record.registerNumber != 5;
            })));
        largest = std::max(largest, frame.totalBytes);
    }
    // The functions reach the shapes the mutations of the table and of the replay show in.
    CHECK(pushes >= 3);
    CHECK(largest > x64::ProbePageBytes);
}

TEST_CASE("FrameDescription.bodyBytesBelowAnOffsetFramePointer")
{
    // A frame pointer set above the stack pointer (`lea rbp, [rsp + 16]`, which Windows' unwind information
    // can describe): push rbp, push rbx, push r12, the frame pointer at rbp's slot, then 32 bytes allocated.
    // The body is what lies below the frame pointer: both pushes after rbp's and the allocation.
    auto const records = std::to_array<UnwindRecord>({
        { .prologueOffset = 1, .operation = UnwindOperation::PushNonvolatile, .registerNumber = 5 },
        { .prologueOffset = 2, .operation = UnwindOperation::PushNonvolatile, .registerNumber = 3 },
        { .prologueOffset = 4, .operation = UnwindOperation::PushNonvolatile, .registerNumber = 12 },
        { .prologueOffset = 9,
          .operation = UnwindOperation::SetFramePointer,
          .registerNumber = 5,
          .size = 16 },
        { .prologueOffset = 13, .operation = UnwindOperation::AllocateSmall, .size = 32 },
    });
    CHECK(frameBodyBytes(records) == 48);
    CHECK(prologueStackBytes(records) == 56);
}
