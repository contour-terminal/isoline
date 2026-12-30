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
    auto code =
        isoline::compiler::Compiler { config, *target, arena, cancellation }.compile(*moduleOf(wat), {});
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

/// Whether @p function holds the canonical epilogue of the frame whose records are @p records, ending in
/// `ret` or in `ret imm16`.
[[nodiscard]] bool returnsCanonically(std::span<uint8_t const> function,
                                      std::span<UnwindRecord const> records)
{
    constexpr auto Ret = uint8_t { 0xc3 };
    constexpr auto RetImmediate16 = uint8_t { 0xc2 };
    auto const epilogue = x64::testing::canonicalEpilogueOf(records);
    REQUIRE(epilogue.back() == Ret);
    auto const pops = std::span { epilogue }.first(epilogue.size() - 1);
    auto rest = function;
    while (true)
    {
        auto const match = std::ranges::search(rest, pops);
        if (match.empty())
            return false;
        auto const after = static_cast<std::size_t>(match.data() - function.data()) + match.size();
        if (after < function.size() && (function[after] == Ret || function[after] == RetImmediate16))
            return true;
        rest = function.subspan(after);
    }
}

/// Whether @p function, a typed entry, ends in its own epilogue, the one of a frame that has a frame pointer:
/// `lea rsp, [rbp]`, `pop rbp`, `ret`. The registers it pushed past rbp hold the host's values by then, so it
/// pops none of them; Windows' unwinder reads this epilogue as it reads the canonical one.
[[nodiscard]] bool returnsByTheFramePointer(std::span<uint8_t const> function)
{
    auto const epilogue = encoded([](x64::Assembler& assembler) {
        assembler.emit(x64::Mnemonic::Lea64RM,
                       { x64::physicalOperand(x64::Gpr::Rsp), x64::at(x64::Gpr::Rbp, 0) });
        assembler.emit(x64::Mnemonic::Pop64R, { x64::physicalOperand(x64::Gpr::Rbp) });
        assembler.emit(x64::Mnemonic::Ret, {});
    });
    // Not std::ranges::ends_with, which libstdc++ 14 lacks.
    return function.size() >= epilogue.size() && std::ranges::equal(function.last(epilogue.size()), epilogue);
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
        if (isoline::execution::testing::isTypedEntryPad(code, frame))
            continue;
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
        // Every frame of these modules returns, through the canonical epilogue only: its ret, or its ret
        // imm16 where the function pops stack arguments (callee-pop, P5b Decision D7).
        auto const typedEntries = std::span { code.callTargets }.subspan(1);
        if (std::ranges::contains(typedEntries, frame.functionOffset))
            CHECK(returnsByTheFramePointer(function));
        else
            CHECK(returnsCanonically(function, own));
    }
    CHECK(records == code.unwindRecords.size());
    for (auto const entry: code.functionOffsets)
        CHECK(std::ranges::contains(starts, entry));
    for (auto const entry: code.adapterOffsets)
        CHECK(std::ranges::contains(starts, entry));
    for (auto const entry: code.callTargets) // the trampoline and the typed entries
        CHECK(std::ranges::contains(starts, entry));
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
            CHECK(code.callTargets
                  == isoline::compiler::hostCallTargetsOf(code.trampolineOffset, code.typedEntryOffsets));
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

namespace
{

/// Tail calls of every shape (P5b Decision D7): $wide's shrinks its stack-argument area (four words to none),
/// $grows' grows it (none to four), $self's jumps to its own entry, $indirect's through a dispatch row. Each
/// function returns too, through the canonical epilogue.
constexpr auto TailCallFrames = std::string_view { R"((module
  (type $t (func (param i64) (result i64)))
  (table 1 funcref) (elem (i32.const 0) $leaf)
  (func $leaf (param i64) (result i64) (local.get 0))
  (func $wide (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)
    (if (result i64) (i64.eqz (local.get 0)) (then (local.get 9)) (else (return_call $leaf (local.get 1)))))
  (func $grows (param i64) (result i64)
    (if (result i64) (i64.eqz (local.get 0)) (then (i64.const 1))
      (else (return_call $wide (local.get 0) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4)
                               (i64.const 5) (i64.const 6) (i64.const 7) (i64.const 8) (i64.const 9)))))
  (func $self (param i64) (result i64)
    (if (result i64) (i64.eqz (local.get 0)) (then (i64.const 2))
      (else (return_call $self (i64.sub (local.get 0) (i64.const 1))))))
  (func $indirect (param i64) (result i64)
    (if (result i64) (i64.eqz (local.get 0)) (then (i64.const 3))
      (else (return_call_indirect (type $t) (local.get 0) (i32.const 0))))))
)" };

/// The bytes a tail call leaves its frame by before its jump: `lea rsp, [rbp + 0]; pop rbp`.
constexpr auto TailEpilogue = std::to_array<uint8_t>({ 0x48, 0x8d, 0x65, 0x00, 0x5d });

/// The jump after it: rel32 to another function, or `rex.w jmp r11`.
constexpr auto RelativeJump = uint8_t { 0xe9 };
constexpr auto RexWJumpR11 = std::to_array<uint8_t>({ 0x49, 0xff, 0xe3 });

/// Whether @p range holds a tail call's epilogue whose jump is @p jump.
[[nodiscard]] bool holdsTailEpilogue(std::span<uint8_t const> range, std::span<uint8_t const> jump)
{
    auto pattern = std::vector<uint8_t>(TailEpilogue.begin(), TailEpilogue.end());
    pattern.insert(pattern.end(), jump.begin(), jump.end());
    return !std::ranges::search(range, pattern).empty();
}

} // namespace

TEST_CASE("FrameDescription.x86TailCallEpilogueRecorded")
{
    // A tail call that keeps its stack-argument area leaves its frame through the canonical epilogue's
    // jumping form, `lea rsp, [rbp]; pop rbp` then its jump, inside its function's range; one that resizes
    // the area moves the frame link first and switches rbp to it, which starts a link-only range (P7's
    // frames-are-code-ranges rule): pushed rbp, rbp established, entered built, right after the function's
    // own range and before its pre-frame range. A Windows target's table encodes them all.
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        {
            CAPTURE(std::to_underlying(abi), std::to_underlying(mode));
            auto const code = compiled(TailCallFrames, mode, abi);
            checkRangesCoverTheCode(code);
            checkFrames(code);
            auto const bytes =
                std::span { reinterpret_cast<uint8_t const*>(code.code.data()), code.code.size() };
            auto const rangeOf = [&](std::size_t frame) {
                return bytes.subspan(code.frames[frame].functionOffset, code.frames[frame].functionBytes);
            };
            auto const frameOf = [&](uint32_t function) {
                auto const found = std::ranges::find(
                    code.frames, code.functionOffsets[function], &FrameDescription::functionOffset);
                REQUIRE(found != code.frames.end());
                return static_cast<std::size_t>(found - code.frames.begin());
            };
            auto const relative = std::array { RelativeJump };
            // $wide and $grows resize: a link-only range after each, holding the jump, then the pre-frame
            // one.
            for (auto const function: { uint32_t { 1 }, uint32_t { 2 } })
            {
                CAPTURE(function);
                auto const frame = frameOf(function);
                REQUIRE(frame + 2 < code.frames.size());
                auto const& linkOnly = code.frames[frame + 1];
                CHECK(linkOnly.prologueBytes == 0);
                CHECK(linkOnly.functionOffset
                      == code.frames[frame].functionOffset + code.frames[frame].functionBytes);
                auto const records =
                    std::span { code.unwindRecords }.subspan(linkOnly.firstRecord, linkOnly.recordCount);
                REQUIRE(records.size() == 2);
                CHECK(records[0].operation == UnwindOperation::PushNonvolatile);
                CHECK(records[1].operation == UnwindOperation::SetFramePointer);
                CHECK(holdsTailEpilogue(rangeOf(frame + 1), relative));
                CHECK_FALSE(holdsTailEpilogue(rangeOf(frame), relative));
                CHECK(code.frames[frame + 2].prologueBytes == 0);
            }
            // $self and $indirect keep their (empty) areas: the jump through r11, in the function's range,
            // and no link-only range (the next is the pre-frame one, then the next function).
            for (auto const function: { uint32_t { 3 }, uint32_t { 4 } })
            {
                CAPTURE(function);
                auto const frame = frameOf(function);
                CHECK(holdsTailEpilogue(rangeOf(frame), RexWJumpR11));
                REQUIRE(frame + 2 < code.frames.size());
                CHECK(code.frames[frame + 1].prologueBytes == 0);
                CHECK(code.frames[frame + 2].prologueBytes != 0);
            }
        }
}

namespace
{

/// A module whose functions reload their context (a return_call_indirect makes it AfterEveryCall, P5b
/// Decision D6), so that every frame has x86-64's context slot, [rbp - 8], pushed before the callee-saved
/// registers: $keep1 … $keep9 each keep that many values live across a call, which takes 1, 2 or 3 of rbx,
/// r12 and r13 (an odd and an even count of saves) and past three spill the rest (an odd and an even count of
/// 8-byte slots), each frame's size rounded to 16 around the slot, the saves and the spills together.
[[nodiscard]] std::string contextSlotShapesModule()
{
    auto text = std::string {
        "(module\n (type $t (func (param i64) (result i64)))\n (table 1 funcref)\n"
        " (elem (i32.const 0) $id)\n"
        " (func $id (type $t) (local.get 0))\n"
        " (func $tail (type $t) (return_call_indirect (type $t) (local.get 0) (i32.const 0)))\n"
    };
    for (auto const kept: std::views::iota(1, 10))
    {
        text += std::format(" (func $keep{} (param $a i64) (result i64)", kept);
        for (auto const index: std::views::iota(0, kept))
            text += std::format(" (local $v{} i64)", index);
        text += "\n";
        for (auto const index: std::views::iota(0, kept))
            text += std::format(
                "  (local.set $v{0} (i64.mul (local.get $a) (i64.const {1})))\n", index, index + 3);
        text += "  (local.set $a (call $tail (local.get $a)))\n  (local.get $a)\n";
        for (auto const index: std::views::iota(0, kept))
            text += std::format("  (local.get $v{}) i64.add\n", index);
        text += " )\n";
    }
    return text + ")\n";
}

} // namespace

TEST_CASE("FrameDescription.x86ContextSlotFramesReplay")
{
    // #201's arm64 frame-layout bug, checked on x86-64: frames with the context slot and 1, 2 or 3 saves and
    // odd and even spills (contextSlotShapesModule()) encode under both host ABIs and both modes, their
    // records replaying to their prologues and their canonical epilogues popping r14 after the saves; each
    // function's records push rbp, then r14 into the context slot, then the saves.
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        {
            CAPTURE(std::to_underlying(abi), std::to_underlying(mode));
            auto const code = compiled(contextSlotShapesModule(), mode, abi);
            checkRangesCoverTheCode(code);
            checkFrames(code);
            for (auto const entry: code.functionOffsets)
            {
                auto const frame = std::ranges::find(code.frames, entry, &FrameDescription::functionOffset);
                REQUIRE(frame != code.frames.end());
                auto const records =
                    std::span { code.unwindRecords }.subspan(frame->firstRecord, frame->recordCount);
                REQUIRE(records.size() >= 3);
                CHECK(records[2].operation == UnwindOperation::PushNonvolatile);
                CHECK(records[2].registerNumber == std::to_underlying(x64::Gpr::R14));
            }
        }
}
