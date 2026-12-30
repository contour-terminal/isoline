// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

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
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/WindowsUnwind.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/testing/StackReplay.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

using isoline::compiler::CompiledCode;
using isoline::compiler::ReturnAddressSigning;
using isoline::compiler::UnwindOperation;
using isoline::compiler::UnwindRecord;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::execution::testing::configFor;
using isoline::execution::testing::moduleOf;
using isoline::runtime::ExecutionMode;

namespace
{

/// Functions that keep integers and floats live across a call (so they save x19 up and d8 up, an odd
/// number of each) and across a loop, a frame past a page (a probe loop), a loop; every one returns.
[[nodiscard]] std::string framesModule()
{
    // $id holds a loop, so that its calls reload the context rather than keep the countdown live across
    // them (#42), as the saves counted below assume.
    auto text = std::string { "(module\n (func $id (param i64) (result i64) (loop) local.get 0)\n"
                              " (func $saves (param $a i64) (param $f f64) (result f64)\n" };
    for (auto const index: std::views::iota(0, 5))
        text += std::format("  (local $i{0} i64) (local $g{0} f64)\n", index);
    for (auto const index: std::views::iota(0, 5))
        text += std::format("  (local.set $i{0} (i64.mul (local.get $a) (i64.const {1})))\n"
                            "  (local.set $g{0} (f64.mul (local.get $f) (f64.const {1})))\n",
                            index,
                            index + 3);
    text += "  (local.set $a (call $id (local.get $a)))\n  (f64.convert_i64_s (local.get $a))\n";
    for (auto const index: std::views::iota(0, 5))
        text +=
            std::format("  (f64.convert_i64_s (local.get $i{0})) f64.add (local.get $g{0}) f64.add\n", index);
    // The same values live across a loop too, whose poll (Deterministic) moves sp in a frame with saves.
    text += "  (loop $l (local.set $a (i64.sub (local.get $a) (i64.const 1)))\n"
            "   (br_if $l (i64.ne (local.get $a) (i64.const 0))))\n";
    for (auto const index: std::views::iota(0, 5))
        text +=
            std::format("  (f64.convert_i64_s (local.get $i{0})) f64.add (local.get $g{0}) f64.add\n", index);
    text += " )\n (func $large (param $a i64) (result i64)\n";
    for (auto const index: std::views::iota(0, 600))
        text += std::format("  (local $l{0} i64)\n", index);
    for (auto const index: std::views::iota(0, 600))
        text += std::format("  (local.set $l{0} (i64.add (local.get $a) (i64.const {0})))\n", index);
    text += "  (local.set $a (call $id (local.get $a)))\n  (local.get $a)\n";
    for (auto const index: std::views::iota(0, 600))
        text += std::format("  (local.get $l{}) i64.add\n", index);
    text += " )\n (func $loop (param i32) (result i32) (local i32)\n"
            "  (loop $l (local.set 1 (i32.add (local.get 1) (local.get 0)))\n"
            "   (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))\n  (local.get 1)))\n";
    return text;
}

[[nodiscard]] CompiledCode compiled(std::string_view wat, ExecutionMode mode, OperatingSystemAbi abi)
{
    auto config = configFor(isoline::compiler::machine::Architecture::Arm64, mode, {});
    config.target.abi = abi;
    auto const target = isoline::compiler::arm64::Arm64Target::create(config.target);
    REQUIRE(target.has_value());
    auto arena = isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto code =
        isoline::compiler::Compiler { config, *target, arena, cancellation }.compile(*moduleOf(wat), {});
    REQUIRE(code.has_value());
    return std::move(*code);
}

/// The instruction @p record of a frame signed as @p signing describes: literal encodings (the Arm ARM),
/// apart from the backend's encoder.
[[nodiscard]] uint32_t instructionOf(UnwindRecord const& record, ReturnAddressSigning signing)
{
    auto const imm7 = [](int64_t offset) {
        return (static_cast<uint32_t>(offset / 8) & 0x7fU) << 15;
    };
    auto const scaled = [](uint32_t offset) {
        return (offset / 8) << 10;
    };
    auto const reg = uint32_t { record.registerNumber };
    switch (record.operation)
    {
        case UnwindOperation::SignReturnAddress: // paciasp; pacibsp
            return isoline::compiler::returnAddressSigningRow(signing).signInstruction;
        case UnwindOperation::SaveFramePointerPair: // stp x29, x30, [sp, #-size]!
            return 0xa980'0000 | imm7(-int64_t { record.size }) | (30U << 10) | (31U << 5) | 29U;
        case UnwindOperation::SetFramePointer: // mov x29, sp
            return 0x9100'0000 | (record.size << 10) | (31U << 5) | 29U;
        case UnwindOperation::SaveRegisterPair: // stp x<r>, x<r+1>, [sp, #size]
            return 0xa900'0000 | imm7(record.size) | ((reg + 1) << 10) | (31U << 5) | reg;
        case UnwindOperation::SaveFloatPair: // stp d<r>, d<r+1>, [sp, #size]
            return 0x6d00'0000 | imm7(record.size) | ((reg + 1) << 10) | (31U << 5) | reg;
        case UnwindOperation::SaveRegister: // str x<r>, [sp, #size]
            return 0xf900'0000 | scaled(record.size) | (31U << 5) | reg;
        case UnwindOperation::SaveFloat: // str d<r>, [sp, #size]
            return 0xfd00'0000 | scaled(record.size) | (31U << 5) | reg;
        case UnwindOperation::AllocateStack: // sub sp, sp, #size (lsl #12 for a multiple of 4096)
            return record.size < 0x1000 ? 0xd100'03ff | (record.size << 10)
                                        : 0xd140'03ff | ((record.size >> 12) << 10);
        default: FAIL("not an arm64 operation"); return 0;
    }
}

/// The 32-bit word at @p offset of @p code.
[[nodiscard]] uint32_t wordAt(std::span<std::byte const> code, uint32_t offset)
{
    auto word = uint32_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 4 }))
        word |= std::to_integer<uint32_t>(code[offset + index]) << (8 * index);
    return word;
}

/// Whether the range at @p offset is a function's tail entry (FunctionLowering::tailEntry()): past the call
/// target's hardening (bti c, paciasp), its first word loads the interrupt flag's address into x16, or, for
/// an entry that releases the caller's frame alone, the frame counts' pair into x12 and x13. A tail entry
/// runs at its function's entry state, sp the entry's and x30 the return address, which an unsigned row's
/// range describes with no record.
[[nodiscard]] bool isTailEntryAt(std::span<std::byte const> code, uint32_t offset)
{
    constexpr auto Bti = uint32_t { 0xD503'245FU };
    constexpr auto Paciasp = uint32_t { 0xD503'233FU };
    while (offset + 4 <= code.size() && (wordAt(code, offset) == Bti || wordAt(code, offset) == Paciasp))
        offset += 4;
    if (offset + 4 > code.size())
        return false;
    auto const flag =
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::InterruptFlag).offset;
    auto const pair =
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::StackValuesLeft).offset;
    auto const loadFlag = uint32_t { 0xF940'0000U } | static_cast<uint32_t>(flag / 8) << 10 | 28U << 5 | 16U;
    auto const loadPair =
        uint32_t { 0xA940'0000U } | static_cast<uint32_t>(pair / 8) << 15 | 13U << 10 | 28U << 5 | 12U;
    auto const word = wordAt(code, offset);
    return word == loadFlag || word == loadPair;
}

/// What checkFrames() saw of the prologues.
struct FrameShapes
{
    bool probed = false; ///< A frame past a page.
    bool saved = false;  ///< A pair of each file and a lone register of each.
    bool slow = false;   ///< A range of its own around the FunctionEntry poll's slow path.
};

/// Checks every frame of @p code: the ranges contiguous from the leading pad to the code's end or its table's
/// alignment, every entry a range's start, every record replaying to the instruction it ends at, and a frame
/// signing exactly when its first record is the signing instruction.
[[nodiscard]] FrameShapes checkFrames(CompiledCode const& code)
{
    auto shapes = FrameShapes {};
    auto sawPairs = std::array { false, false };
    auto sawSingles = std::array { false, false };
    REQUIRE_FALSE(code.frames.empty());
    auto end = uint64_t { isoline::compiler::LeadingPadBytes };
    auto records = uint32_t { 0 };
    auto starts = std::vector<uint32_t> {};
    for (auto const [index, frame]: core::views::enumerate(code.frames))
    {
        CAPTURE(index, frame.functionOffset, frame.functionBytes, frame.prologueBytes);
        CHECK(frame.functionOffset == end);
        REQUIRE(frame.functionBytes != 0);
        end = uint64_t { frame.functionOffset } + frame.functionBytes;
        CHECK(frame.firstRecord == records);
        records += frame.recordCount;
        REQUIRE(records <= code.unwindRecords.size());
        starts.push_back(frame.functionOffset);
        auto const own = std::span { code.unwindRecords }.subspan(frame.firstRecord, frame.recordCount);
        if (own.empty() && isTailEntryAt(code.code, frame.functionOffset))
        {
            CHECK(frame.signing == ReturnAddressSigning::None);
            continue;
        }
        if (isoline::execution::testing::isTypedEntryPad(code, frame))
        {
            CHECK(frame.signing == ReturnAddressSigning::None);
            continue;
        }
        REQUIRE_FALSE(own.empty());
        CHECK(frame.prologueBytes == own.back().prologueOffset);
        CHECK((frame.signing != ReturnAddressSigning::None)
              == (own.front().operation == UnwindOperation::SignReturnAddress));
        for (auto const& record: own)
        {
            CAPTURE(record.prologueOffset,
                    std::to_underlying(record.operation),
                    record.registerNumber,
                    record.size);
            CHECK(record.function == static_cast<uint32_t>(index));
            REQUIRE(record.prologueOffset >= 4);
            CHECK(wordAt(code.code, frame.functionOffset + record.prologueOffset - 4)
                  == instructionOf(record, frame.signing));
            shapes.probed =
                shapes.probed || (record.operation == UnwindOperation::AllocateStack && record.size >= 4096);
            sawPairs[0] = sawPairs[0] || record.operation == UnwindOperation::SaveRegisterPair;
            sawPairs[1] = sawPairs[1] || record.operation == UnwindOperation::SaveFloatPair;
            sawSingles[0] = sawSingles[0] || record.operation == UnwindOperation::SaveRegister;
            sawSingles[1] = sawSingles[1] || record.operation == UnwindOperation::SaveFloat;
        }
        // The slow path's range starts at its frame record, not at a call target.
        shapes.slow = shapes.slow
                      || (own.front().prologueOffset == 4
                          && own.front().operation == UnwindOperation::SaveFramePointerPair
                          && !std::ranges::contains(code.functionOffsets, frame.functionOffset));
    }
    CHECK(records == code.unwindRecords.size());
    if (code.unwindTableBytes == 0)
        CHECK(end == code.code.size());
    else
        CHECK(code.unwindTableOffset - end < isoline::compiler::UnwindTableAlignment);
    for (auto const entry: code.functionOffsets)
        CHECK(std::ranges::contains(starts, entry));
    for (auto const entry: code.adapterOffsets)
        CHECK(std::ranges::contains(starts, entry));
    for (auto const entry: code.callTargets) // the trampoline and the typed entries
        CHECK(std::ranges::contains(starts, entry));
    shapes.saved = sawPairs[0] && sawPairs[1] && sawSingles[0] && sawSingles[1];
    return shapes;
}

/// Where a function's frame is, relative to the stack pointer it was entered with.
struct StackState
{
    int64_t sp = 0; ///< The stack pointer.
    int64_t fp = 0; ///< The frame pointer, once the prologue sets it.
};

/// Where the prologue of @p records stored each register it saved (by DWARF-like key: the general
/// register's number, or 32 plus the float register's), and the state it leaves: its records replayed
/// forward.
struct PrologueReplay
{
    std::array<std::optional<int64_t>, 64> slots {}; ///< Each saved register's slot.
    StackState state;                                ///< sp and fp past the prologue.
};

[[nodiscard]] PrologueReplay replayForward(std::span<UnwindRecord const> records)
{
    auto replay = PrologueReplay {};
    auto& state = replay.state;
    for (auto const& record: records)
    {
        auto const reg = std::size_t { record.registerNumber };
        auto const size = int64_t { record.size };
        switch (record.operation)
        {
            case UnwindOperation::SignReturnAddress: break;
            case UnwindOperation::SaveFramePointerPair:
                state.sp -= size;
                replay.slots[29] = state.sp;
                replay.slots[30] = state.sp + 8;
                break;
            case UnwindOperation::SetFramePointer: state.fp = state.sp + size; break;
            case UnwindOperation::SaveRegisterPair:
                replay.slots[reg + 1] = state.sp + size + 8;
                [[fallthrough]];
            case UnwindOperation::SaveRegister: replay.slots[reg] = state.sp + size; break;
            case UnwindOperation::SaveFloatPair:
                replay.slots[32 + reg + 1] = state.sp + size + 8;
                [[fallthrough]];
            case UnwindOperation::SaveFloat: replay.slots[32 + reg] = state.sp + size; break;
            case UnwindOperation::AllocateStack: state.sp -= size; break;
            default: FAIL("not an arm64 operation"); break;
        }
    }
    return replay;
}

/// Unwinds @p state as Windows' arm64 unwinder does past a function's prologue: @p records' codes in
/// reverse, each undone against the stack pointer the ones after it left (set_fp moving sp back to the
/// frame pointer). Fails a check wherever a code reads a save from another slot than the prologue stored
/// it to, or the caller's stack pointer is not recovered.
void checkWindowsUnwindFrom(StackState state,
                            std::span<UnwindRecord const> records,
                            PrologueReplay const& prologue)
{
    for (auto const& record: std::views::reverse(records))
    {
        auto const reg = std::size_t { record.registerNumber };
        auto const size = int64_t { record.size };
        switch (record.operation)
        {
            case UnwindOperation::SignReturnAddress: break;
            case UnwindOperation::AllocateStack: state.sp += size; break;
            case UnwindOperation::SetFramePointer: state.sp = state.fp - size; break;
            case UnwindOperation::SaveRegisterPair:
                CHECK(prologue.slots[reg + 1] == state.sp + size + 8);
                [[fallthrough]];
            case UnwindOperation::SaveRegister: CHECK(prologue.slots[reg] == state.sp + size); break;
            case UnwindOperation::SaveFloatPair:
                CHECK(prologue.slots[32 + reg + 1] == state.sp + size + 8);
                [[fallthrough]];
            case UnwindOperation::SaveFloat: CHECK(prologue.slots[32 + reg] == state.sp + size); break;
            case UnwindOperation::SaveFramePointerPair:
                CHECK(prologue.slots[29] == state.sp);
                state.sp += size;
                break;
            default: FAIL("not an arm64 operation"); break;
        }
    }
    CHECK(state.sp == 0);
}

/// How an instruction word moves sp or x29, as far as compiled functions write them.
struct StackWrite
{
    enum class Register : uint8_t
    {
        StackPointer,
        FramePointer,
    };
    Register written;             ///< What it writes.
    std::optional<Register> base; ///< What the new value is relative to; none for an unknown source.
    int64_t delta = 0;            ///< The bytes added to it.
};

/// The stack-pointer or frame-pointer write of @p word, if it makes one: add/sub immediate (with its
/// `lsl #12`), a pre- or post-indexed pair or single transfer on sp, or any other write of sp (an unknown
/// source, which the walk refuses).
[[nodiscard]] std::optional<StackWrite> stackWriteOf(uint32_t word)
{
    using enum StackWrite::Register;
    auto const rd = word & 31U;
    auto const rn = (word >> 5) & 31U;
    auto const registerOf = [](uint32_t number) -> std::optional<StackWrite::Register> {
        if (number == 31)
            return StackPointer;
        if (number == 29)
            return FramePointer;
        return std::nullopt;
    };
    if ((word & 0xff00'0000U) == 0x9100'0000U || (word & 0xff00'0000U) == 0xd100'0000U) // add/sub (immediate)
    {
        if (rd != 31 && rd != 29)
            return std::nullopt;
        auto const amount = int64_t { (word >> 10) & 0xfffU } << (((word >> 22) & 1U) != 0 ? 12 : 0);
        return StackWrite { .written = rd == 31 ? StackPointer : FramePointer,
                            .base = registerOf(rn),
                            .delta = (word & 0x4000'0000U) != 0 ? -amount : amount };
    }
    if (((word >> 27) & 7U) == 5U && (((word >> 23) & 7U) == 1U || ((word >> 23) & 7U) == 3U) && rn == 31)
    {
        // A pair transfer with writeback on sp: imm7 scaled by the transfer's width.
        auto const scale = (word >> 30) == 2U || ((word >> 30) == 1U && ((word >> 26) & 1U) != 0) ? 8 : 4;
        auto const imm7 = static_cast<int64_t>((word >> 15) & 0x7fU) - (((word >> 21) & 1U) != 0 ? 128 : 0);
        return StackWrite { .written = StackPointer, .base = StackPointer, .delta = imm7 * scale };
    }
    if (((word >> 27) & 7U) == 7U && ((word >> 24) & 3U) == 0U && ((word >> 21) & 1U) == 0U
        && ((word >> 10) & 1U) != 0 && rn == 31)
    {
        // A single transfer with writeback on sp: imm9, unscaled.
        auto const imm9 = static_cast<int64_t>((word >> 12) & 0x1ffU) - (((word >> 20) & 1U) != 0 ? 512 : 0);
        return StackWrite { .written = StackPointer, .base = StackPointer, .delta = imm9 };
    }
    if (((word & 0x7fe0'0000U) == 0x0b20'0000U || (word & 0x7fe0'0000U) == 0x4b20'0000U) && rd == 31)
        return StackWrite { .written = StackPointer, .base = std::nullopt }; // add/sub (extended register)
    return std::nullopt;
}

/// Whether @p word returns: ret, retaa or retab.
[[nodiscard]] bool returns(uint32_t word)
{
    return word == 0xd65f'03c0U || word == 0xd65f'0bffU || word == 0xd65f'0fffU;
}

/// `mov x16, sp`: the trampoline's copy of the stack pointer it records as the entry's.
constexpr auto MoveScratchFromStackPointer = uint32_t { 0x9100'03f0U };

/// `mov sp, x16`: the trap exit's reset to the entry's stack pointer, which it loaded into x16.
constexpr auto MoveStackPointerFromScratch = uint32_t { 0x9100'021fU };

/// `ldr x<t>, [x<n>, #offset]` (unsigned scaled offset), without its offset and registers.
constexpr auto LoadX = uint32_t { 0xf940'0000U };

/// `str x<t>, [x<n>, #offset]` (unsigned scaled offset), without its offset and registers.
constexpr auto StoreX = uint32_t { 0xf900'0000U };

/// The byte offset of @p word if it is @p transfer (LoadX or StoreX) of x16 at x28: x16 to or from a field
/// of the ExecutionState.
[[nodiscard]] std::optional<uint32_t> stateTransferOf(uint32_t word, uint32_t transfer)
{
    if ((word & 0xffc0'03ffU) != (transfer | (28U << 5) | 16U))
        return std::nullopt;
    return ((word >> 10) & 0xfffU) * 8;
}

/// What checkStackMoves() saw.
struct StackMoves
{
    int bodyMoves = 0; ///< Writes of sp relative to sp in a body (the poll slow paths').
    int resets = 0;    ///< Writes of sp from x16 holding a stack pointer recorded earlier (the trap exit's).
};

/// Walks every range of @p code past its prologue (every function's, its entry poll's slow path, each
/// adapter's and the trampoline's), following each write of sp and x29, and at every instruction where the
/// frame record is still in place checks that Windows' unwinder, replaying the range's codes, finds every
/// save and the caller's sp. The tail after the frame record's reload, up to the return, is the epilogue's,
/// which the table describes no scope for. x16 is followed through the ExecutionState fields it is stored to
/// and loaded from, so that the trap exit's `mov sp, x16` is a write from a known source: the stack pointer
/// the trampoline recorded as the entry's.
/// @return What the walk saw.
[[nodiscard]] StackMoves checkStackMoves(CompiledCode const& code)
{
    auto moves = StackMoves {};
    for (auto const& frame: code.frames)
    {
        auto scratch = std::optional<int64_t> {};
        auto stateFields = std::vector<std::pair<uint32_t, std::optional<int64_t>>> {};
        auto const records = std::span { code.unwindRecords }.subspan(frame.firstRecord, frame.recordCount);
        auto const prologue = replayForward(records);
        auto state = prologue.state;
        auto inEpilogueTail = false;
        auto const end = frame.functionOffset + frame.functionBytes;
        for (auto const word: std::views::iota((frame.functionOffset + frame.prologueBytes) / 4, end / 4))
        {
            auto const offset = word * 4;
            if (std::ranges::any_of(code.dataRanges, [&](isoline::compiler::CodeRange const& data) {
                    return offset >= data.offset && offset < data.offset + data.size;
                }))
                continue;
            CAPTURE(frame.functionOffset, offset);
            if (!inEpilogueTail)
                checkWindowsUnwindFrom(state, records, prologue);
            auto const instruction = wordAt(code.code, offset);
            if (instruction == MoveScratchFromStackPointer)
            {
                scratch = state.sp;
                continue;
            }
            if (auto const field = stateTransferOf(instruction, StoreX))
            {
                std::erase_if(stateFields, [&](auto const& stored) { return stored.first == *field; });
                stateFields.emplace_back(*field, scratch);
                continue;
            }
            if (auto const field = stateTransferOf(instruction, LoadX))
            {
                auto const stored = std::ranges::find_if(
                    stateFields, [&](auto const& entry) { return entry.first == *field; });
                scratch = stored != stateFields.end() ? stored->second : std::nullopt;
                continue;
            }
            if (instruction == MoveStackPointerFromScratch)
            {
                CAPTURE(instruction);
                REQUIRE(scratch.has_value());
                state.sp = *scratch;
                ++moves.resets;
                continue;
            }
            if (returns(instruction))
            {
                // What follows a return is entered by a branch from the body.
                state = prologue.state;
                inEpilogueTail = false;
                continue;
            }
            auto const write = stackWriteOf(instruction);
            if (!write)
                continue;
            CAPTURE(instruction);
            REQUIRE(write->base.has_value());
            auto const base = *write->base == StackWrite::Register::StackPointer ? state.sp : state.fp;
            if (write->written == StackWrite::Register::FramePointer)
            {
                state.fp = base + write->delta;
                continue;
            }
            state.sp = base + write->delta;
            // The frame record's reload leaves sp at the caller's: the epilogue's tail begins.
            inEpilogueTail = state.sp == 0;
            moves.bodyMoves += inEpilogueTail || *write->base == StackWrite::Register::FramePointer ? 0 : 1;
        }
    }
    return moves;
}
} // namespace

TEST_CASE("Arm64Frame.recordsReplayToThePrologues")
{
    // Every compiled function, its entry poll's slow path, the trampoline and every adapter, for every OS row
    // (System V's frames sign) and both modes (Deterministic's entries poll): the ranges cover the code, the
    // records replay to the instructions the prologues emitted, and a Windows target's table is the encoding
    // of its frames, right after the code; the others carry none.
    auto const text = framesModule();
    auto shapes = FrameShapes {};
    for (auto const abi:
         { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows, OperatingSystemAbi::Apple })
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        {
            CAPTURE(std::to_underlying(abi), std::to_underlying(mode));
            auto const code = compiled(text, mode, abi);
            auto const seen = checkFrames(code);
            shapes.probed = shapes.probed || seen.probed;
            shapes.saved = shapes.saved || seen.saved;
            shapes.slow = shapes.slow || seen.slow;
            if (abi != OperatingSystemAbi::Windows)
            {
                CHECK(code.unwindTableBytes == 0);
                continue;
            }
            REQUIRE(code.unwindTableBytes != 0);
            CHECK(code.unwindTableOffset % isoline::compiler::UnwindTableAlignment == 0);
            CHECK(uint64_t { code.unwindTableOffset } + code.unwindTableBytes == code.code.size());
            auto const table =
                isoline::compiler::encodeWindowsUnwindInfo(isoline::platform::Architecture::Arm64,
                                                           code.frames,
                                                           code.unwindRecords,
                                                           code.unwindTableOffset);
            CHECK(std::ranges::equal(std::span { code.code }.subspan(code.unwindTableOffset), table));
        }
    // The module reaches every shape the prologues take.
    CHECK(shapes.probed);
    CHECK(shapes.saved);
    CHECK(shapes.slow);
}

TEST_CASE("Arm64Frame.rangesCoverTheCode")
{
    // The edges: a module without a function (the trampoline right after the leading pad), one function, and
    // two.
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        for (auto const* const wat: { "(module)",
                                      "(module (func (result i32) (i32.const 1)))",
                                      "(module (func) (func (param i64) (result i64) (local.get 0)))" })
            for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
            {
                CAPTURE(std::to_underlying(abi), wat, std::to_underlying(mode));
                std::ignore = checkFrames(compiled(wat, mode, abi));
            }
}

TEST_CASE("Arm64Frame.everyStackMoveIsUnwound")
{
    // Windows replays a range's codes in reverse wherever it unwinds past the prologue, each against the sp
    // the ones after it left: sp may move in the body (a poll's slow path keeps registers below it, around
    // PollSlow), so the frame pointer must be set after the saves, its code undone before theirs, and set_fp
    // repairs sp before any save is read. Every instruction of every range: the functions, the entry polls'
    // slow paths, the adapters and the trampoline, whose trap exit resets sp to the entry's; both modes
    // (Deterministic's entries and loops poll).
    auto const text = framesModule();
    auto moves = StackMoves {};
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        CAPTURE(std::to_underlying(mode));
        auto const seen = checkStackMoves(compiled(text, mode, OperatingSystemAbi::Windows));
        moves.bodyMoves += seen.bodyMoves;
        moves.resets += seen.resets;
    }
    // The module reaches a body that moves sp, and each compile's trap exit.
    CHECK(moves.bodyMoves > 0);
    CHECK(moves.resets == 2);
}

TEST_CASE("Arm64Frame.bodyBytesAreTheLoweredFrames")
{
    // The unwinder resumes a landing pad at the stack pointer frameBodyBytes() replays a frame's records to:
    // for lowered frames, one with x19 up and d8 up saved and one past a page, it is the body below the save
    // area (frameShapeOf()), the frame pointer lying at the bottom of the frame record; and the records'
    // whole stack movement (every UnwindStackEffectTable row they use, the frame record's pre-indexed store
    // before the frame pointer too) is the whole frame.
    namespace arm64 = isoline::compiler::arm64;
    auto const bytes = arm64::testing::bytesOf(framesModule());
    auto const target = arm64::testing::targetOf(arm64::testing::descriptionOf({}));
    auto saves = std::size_t { 0 };
    auto largest = uint64_t { 0 };
    for (auto const codeIndex: { uint32_t { 1 }, uint32_t { 2 } }) // $saves, $large
    {
        CAPTURE(codeIndex);
        auto selected = arm64::testing::selectOf(
            bytes,
            { .frame = arm64::testing::FrameRewrite::None, .translation = { .codeIndex = codeIndex } });
        auto& memory = selected->translated->memory;
        auto const allocator = isoline::compiler::registerallocation::LinearScanAllocator {
            isoline::compiler::CompileLimits {}
        };
        auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
        auto const frame = allocator.allocate(*selected->function,
                                              target,
                                              selected->translated->module->frameCost(codeIndex),
                                              arm64::testing::neverInterrupted,
                                              *allocationArena);
        REQUIRE(frame.has_value());
        auto buffer = isoline::compiler::machine::CodeBuffer { memory };
        auto const labels = std::array { buffer.createLabel(), buffer.createLabel() };
        REQUIRE(target
                    .encode(*selected->function,
                            *frame,
                            isoline::compiler::machine::ModuleLabels {
                                .functions = std::span { labels }.first(1), .trapExit = labels[1] },
                            buffer,
                            arm64::testing::neverInterrupted)
                    .has_value());
        REQUIRE_FALSE(buffer.frames().empty());
        auto const& range = buffer.frames().front();
        auto const records = buffer.unwindRecords().subspan(range.firstRecord, range.recordCount);
        auto const shape = arm64::frameShapeOf(*frame, memory);
        CAPTURE(frame->totalBytes, shape.saveAreaBytes, shape.saves.size());
        CHECK(isoline::compiler::frameBodyBytes(records) == shape.bodyBytes);
        CHECK(isoline::compiler::testing::prologueStackBytes(records) == frame->totalBytes);
        saves = std::max(saves, shape.saves.size());
        largest = std::max(largest, frame->totalBytes);
    }
    // The functions reach the shapes the mutations of the table and of the replay show in.
    CHECK(saves >= 4);
    CHECK(largest > arm64::ProbePageBytes);
}

TEST_CASE("FrameDescription.tailCallEpilogueRecorded")
{
    // A tail call's epilogue on arm64 (P5b Decision D7): once x29 and x30 are the caller's again, x30
    // authenticated where the row signs, and sp the callee's entry, the branch is a range of its own with no
    // record (the frame restored: the return address in x30, sp as the callee finds it), for DWARF-free POSIX
    // walkers and Windows' unwinder alike; the code after the branch is the function's again, a range entered
    // with its frame built, whose records describe that frame at its first byte. Under SystemV (signed) and
    // Windows, both modes; with stack arguments, so that sp moves inside the restored range too.
    constexpr auto Wat = std::string_view { R"((module
  (type $wide (func (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (table 1 funcref)
  (func $f (param i64) (result i64)
    (if (result i64) (i64.eqz (local.get 0)) (then (i64.const 1))
      (else (return_call $f (i64.sub (local.get 0) (i64.const 1))))))
  (func (param i64) (result i64)
    (if (result i64) (i64.eqz (local.get 0))
      (then (return_call_indirect (type $wide) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
              (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (i32.const 0)))
      (else (i64.const 2))))
))" };
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        {
            CAPTURE(std::to_underlying(abi), std::to_underlying(mode));
            auto const code = compiled(Wat, mode, abi);
            auto restored = std::size_t { 0 };
            for (auto const [index, frame]: core::views::enumerate(code.frames))
            {
                if (frame.recordCount != 0 || isTailEntryAt(code.code, frame.functionOffset)
                    || isoline::execution::testing::isTypedEntryPad(code, frame))
                    continue;
                ++restored;
                CAPTURE(index, frame.functionOffset, frame.functionBytes);
                CHECK(frame.signing == ReturnAddressSigning::None);
                REQUIRE(frame.functionBytes >= 4);
                // It holds the branch alone: b to the callee, or mov x16, x11; br x16. sp is the callee's
                // entry by then, x30 authenticated and the caller's, which is all the range says.
                auto const last = wordAt(code.code, frame.functionOffset + frame.functionBytes - 4);
                if (frame.functionBytes == 4)
                    CHECK((last & 0xFC00'0000U) == 0x1400'0000U);
                else
                {
                    CHECK(frame.functionBytes == 8);
                    CHECK(wordAt(code.code, frame.functionOffset) == 0xAA0B'03F0U);
                    CHECK(last == 0xD61F'0200U);
                }
                // The words before it moved sp last, or authenticated x30 where nothing moved it: autiasp
                // under SystemV, or the ldp x29, x30, [sp], #N otherwise.
                auto const before = wordAt(code.code, frame.functionOffset - 4);
                CHECK(((before & 0xFF80'03FFU) == 0x9100'03FFU || before == 0xD503'23BFU
                       || (before & 0xFFC0'7FFFU) == 0xA8C0'7BFDU));
                // The function's range resumes past it, entered with its frame built: the records of the
                // range it interrupted, every one at its first byte.
                REQUIRE(static_cast<std::size_t>(index) + 1 < code.frames.size());
                REQUIRE(index > 0);
                auto const& resumed = code.frames[static_cast<std::size_t>(index) + 1];
                auto const& interrupted = code.frames[static_cast<std::size_t>(index) - 1];
                CHECK(resumed.functionOffset == frame.functionOffset + frame.functionBytes);
                CHECK(resumed.prologueBytes == 0);
                CHECK(resumed.signing == interrupted.signing);
                auto const own =
                    std::span { code.unwindRecords }.subspan(resumed.firstRecord, resumed.recordCount);
                REQUIRE_FALSE(own.empty());
                CHECK(std::ranges::all_of(
                    own, [](UnwindRecord const& record) { return record.prologueOffset == 0; }));
                CHECK(std::ranges::any_of(own, [](UnwindRecord const& record) {
                    return record.operation == UnwindOperation::SetFramePointer;
                }));
            }
            CHECK(restored == 2); // one per tail call
            if (abi == OperatingSystemAbi::Windows)
                CHECK(code.unwindTableBytes != 0);
        }
}
