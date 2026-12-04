// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ranges>
#include <span>
#include <thread>
#include <vector>

#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/WindowsUnwind.hpp>
#include <isoline/execution/testing/UnwindProbeCode.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/UnwindRegistration.hpp>

using isoline::compiler::ReturnAddressSigning;
using isoline::compiler::UnwindOperation;
using isoline::compiler::UnwindRecord;
using isoline::execution::testing::SealedUnwindProbe;
using isoline::execution::testing::unwindProbeCodeOf;
using isoline::execution::testing::UnwindProbeRows;

namespace
{

/// The 32-bit word at @p offset of @p bytes, little-endian.
[[nodiscard]] uint32_t wordAt(std::span<std::byte const> bytes, std::size_t offset)
{
    auto word = uint32_t { 0 };
    for (auto const index: { 0U, 1U, 2U, 3U })
        word |= std::to_integer<uint32_t>(bytes[offset + index]) << (8 * index);
    return word;
}

/// The arm64 instruction @p record of a frame signed as @p signing describes, as a prologue emitter spells
/// it: the replay a frame's code must match. Literal encodings (the Arm ARM), apart from UnwindProbeCode's
/// own encoder and FrameDescription.hpp's table.
[[nodiscard]] uint32_t instructionOf(UnwindRecord const& record, ReturnAddressSigning signing)
{
    auto const imm7 = [](int64_t offset) {
        return (static_cast<uint32_t>(offset / 8) & 0x7fU) << 15;
    };
    auto const reg = uint32_t { record.registerNumber };
    switch (record.operation)
    {
        case UnwindOperation::SignReturnAddress: // paciasp; pacibsp
            return signing == ReturnAddressSigning::KeyBSpModifier ? 0xd503'237f : 0xd503'233f;
        case UnwindOperation::SaveFramePointerPair: // stp x29, x30, [sp, #-size]!
            return 0xa980'0000 | imm7(-int64_t { record.size }) | (30U << 10) | (31U << 5) | 29U;
        case UnwindOperation::SetFramePointer: // mov x29, sp; add x29, sp, #size
            return 0x9100'0000 | (record.size << 10) | (31U << 5) | 29U;
        case UnwindOperation::SaveRegisterPair: // stp x<r>, x<r+1>, [sp, #size]
            return 0xa900'0000 | imm7(record.size) | ((reg + 1) << 10) | (31U << 5) | reg;
        case UnwindOperation::SaveFloatPair: // stp d<r>, d<r+1>, [sp, #size]
            return 0x6d00'0000 | imm7(record.size) | ((reg + 1) << 10) | (31U << 5) | reg;
        case UnwindOperation::AllocateStack: // sub sp, sp, #size (lsl #12 past 4095)
            return record.size < 0x1000 ? 0xd100'03ff | (record.size << 10)
                                        : 0xd140'03ff | ((record.size >> 12) << 10);
        default: FAIL("not an arm64 operation"); return 0;
    }
}

} // namespace

TEST_CASE("FrameDescription.arm64PrologueMatchesRecords")
{
    // Every frame's records replay to its prologue's instructions, one 4-byte instruction per record, ending
    // exactly at its prologueBytes; an instruction between them that no record names is the stack probe's
    // call (`mov x15, #allocation / 16; bl stackProbe`), where the frame allocates a page or more. The
    // frames cover the code they describe; the leaves (stackProbe, strip) have no prologue. P6 adds its
    // encoder's output as rows here.
    auto const& row = UnwindProbeRows[GENERATE(range(std::size_t { 0 }, UnwindProbeRows.size()))];
    CAPTURE(row.name);
    auto const probe = unwindProbeCodeOf(row);
    REQUIRE(probe.frames.size() == 4);
    auto const code = std::span<std::byte const> { probe.code };
    auto unnamed = std::vector<uint32_t> {};
    for (auto const& frame: probe.frames)
    {
        CAPTURE(frame.functionOffset);
        auto const records = std::span { probe.records }.subspan(frame.firstRecord, frame.recordCount);
        if (records.empty())
        {
            CHECK(frame.prologueBytes == 0);
            CHECK(frame.signing == ReturnAddressSigning::None);
            continue;
        }
        CHECK(frame.prologueBytes == records.back().prologueOffset);
        auto next = records.begin();
        for (auto const end: std::views::iota(uint32_t { 1 }, (frame.prologueBytes / 4) + 1)
                                 | std::views::transform([](uint32_t index) { return 4 * index; }))
        {
            CAPTURE(end);
            auto const word = wordAt(code, frame.functionOffset + end - 4);
            if (next != records.end() && next->prologueOffset == end)
                CHECK(word == instructionOf(*next++, frame.signing));
            else
                unnamed.push_back(word);
        }
        CHECK(next == records.end());
        // The arm64 backend's prologue order: the frame record, the saves, and only then x29, so that
        // Windows' reverse replay moves sp back to x29 before it reads a save.
        auto const framePointer =
            std::ranges::find(records, UnwindOperation::SetFramePointer, &UnwindRecord::operation);
        REQUIRE(framePointer != records.end());
        CHECK(std::ranges::none_of(std::ranges::subrange(framePointer, records.end()),
                                   [](UnwindRecord const& record) {
                                       return record.operation == UnwindOperation::SaveFramePointerPair
                                              || record.operation == UnwindOperation::SaveRegisterPair
                                              || record.operation == UnwindOperation::SaveFloatPair
                                              || record.operation == UnwindOperation::SaveRegister
                                              || record.operation == UnwindOperation::SaveFloat;
                                   }));
        CHECK(frame.signing
              == (records.front().operation == UnwindOperation::SignReturnAddress
                      ? row.signing
                      : ReturnAddressSigning::None));
    }
    if (isoline::execution::testing::probesTheStack(row.allocation))
    {
        // movz x15, #allocation / 16; bl to stackProbe, from the instruction after the movz.
        REQUIRE(unnamed.size() == 2);
        CHECK(unnamed[0] == (0xd280'000fU | ((row.allocation / 16) << 5)));
        CHECK((unnamed[1] & 0xfc00'0000U) == 0x9400'0000U);
        // The bl lies right before the allocation, the probe's last prologue instruction.
        auto const callAt = probe.probeOffset + probe.frames[1].prologueBytes - 8;
        CHECK(callAt + ((unnamed[1] & 0x03ff'ffffU) * 4) == probe.stackProbeOffset);
        CHECK(probe.stackProbeCallReturnOffset == callAt + 4);
    }
    else
    {
        CHECK(unnamed.empty());
        CHECK(probe.stackProbeCallReturnOffset == 0);
    }
    CHECK(probe.frames[0].functionOffset == probe.outerOffset);
    CHECK(probe.frames[1].functionOffset == probe.probeOffset);
    CHECK(probe.frames[2].functionOffset == probe.stackProbeOffset);
    CHECK(probe.frames[3].functionOffset == probe.stripOffset);
    for (auto const index: std::views::iota(std::size_t { 1 }, probe.frames.size()))
        CHECK(probe.frames[index - 1].functionOffset + probe.frames[index - 1].functionBytes
              <= probe.frames[index].functionOffset);
    CHECK(probe.frames.back().functionOffset + probe.frames.back().functionBytes <= probe.unwindTableOffset);
    // Known words: the frame record's push, the first save and, after outer's nine pairs, the frame pointer;
    // strip's xpaclri.
    CHECK(wordAt(code, probe.outerOffset) == 0xa9b6'7bfd);      // stp x29, x30, [sp, #-160]!
    CHECK(wordAt(code, probe.outerOffset + 4) == 0xa901'53f3);  // stp x19, x20, [sp, #16]
    CHECK(wordAt(code, probe.outerOffset + 40) == 0x9100'03fd); // mov x29, sp
    CHECK(wordAt(code, probe.stripOffset + 8) == 0xd503'20ff);  // xpaclri
}

TEST_CASE("UnwindProbe.breakpointReplacesOnlyTheStackProbesReturn")
{
    // A test stops inside stackProbe at a breakpoint where its ret was (UnwindExecuted's arm64 case): the
    // last instruction of stackProbe's frame, and the only word that changes.
    auto const& row = UnwindProbeRows[GENERATE(range(std::size_t { 0 }, UnwindProbeRows.size()))];
    CAPTURE(row.name);
    auto const probe = unwindProbeCodeOf(row);
    auto const breaking = isoline::execution::testing::breakingInStackProbe(probe);
    auto const& stackProbe = probe.frames[2];
    CHECK(probe.stackProbeReturnOffset + 4 == stackProbe.functionOffset + stackProbe.functionBytes);
    CHECK(wordAt(probe.code, probe.stackProbeReturnOffset) == 0xd65f'03c0);    // ret
    CHECK(wordAt(breaking.code, probe.stackProbeReturnOffset) == 0xd43e'0000); // brk #0xf000
    auto differing = std::vector<std::size_t> {};
    for (auto const offset: std::views::iota(std::size_t { 0 }, probe.code.size()))
        if (probe.code[offset] != breaking.code[offset])
            differing.push_back(offset / 4);
    differing.erase(std::ranges::unique(differing).begin(), differing.end());
    CHECK(differing == std::vector<std::size_t> { probe.stackProbeReturnOffset / 4 });
}

TEST_CASE("UnwindProbe.tableDescribesEveryFrame")
{
    // One 8-byte entry per frame, then their .xdata; the probe's codes end in pac_sign_lr, end where it
    // signs, and start with alloc_l and the stack probe call's two nops where it probes.
    auto const& row = UnwindProbeRows[GENERATE(range(std::size_t { 0 }, UnwindProbeRows.size()))];
    CAPTURE(row.name);
    auto const probe = unwindProbeCodeOf(row);
    auto const code = std::span<std::byte const> { probe.code };
    auto const table = code.subspan(probe.unwindTableOffset);
    auto const region =
        isoline::platform::Region { .base = const_cast<std::byte*>(code.data()), .bytes = code.size() };
    CHECK(isoline::platform::functionTableEntryCount(region, table, isoline::platform::Arm64FunctionEntry)
          == probe.frames.size());
    for (auto const [index, frame]: core::views::enumerate(probe.frames))
        CHECK(wordAt(table, 8 * static_cast<std::size_t>(index)) == frame.functionOffset);
    auto const xdata = wordAt(table, 12);
    auto const header = wordAt(code, xdata);
    CHECK((header & 0x3ffffU) == probe.frames[1].functionBytes / 4);
    auto const codes = code.subspan(xdata + 4, std::size_t { 4 } * (header >> 27));
    auto const end = std::ranges::find(codes, isoline::compiler::Arm64UnwindEnd);
    REQUIRE(end != codes.end());
    auto const signs = row.signing != ReturnAddressSigning::None;
    CHECK((*(end - 1) == std::byte { 0xfc }) == signs);
    if (isoline::execution::testing::probesTheStack(row.allocation))
    {
        CHECK(codes[0] == std::byte { 0xe0 }); // alloc_l
        CHECK(codes[4] == isoline::compiler::Arm64UnwindNop);
        CHECK(codes[5] == isoline::compiler::Arm64UnwindNop);
    }
}

namespace
{

/// What a frame-record walk saw from inside capture: probe's frame record.
struct FrameRecordWalk
{
    uint64_t savedFramePointer = 0; ///< [x29]: outer's frame pointer.
    uint64_t savedReturn = 0;       ///< [x29 + 8]: the return address into outer, signed where probe signs.
    uint64_t framePointer = 0;      ///< probe's x29.
    uint32_t calls = 0;             ///< How often capture ran.
};

/// The walk the capture fills (capture takes no context of its own: x0 is probe's frame pointer).
thread_local FrameRecordWalk* walkOfThisThread = nullptr;

/// Reads probe's frame record.
void readFrameRecord(void* framePointer)
{
    auto& walk = *walkOfThisThread;
    ++walk.calls;
    walk.framePointer = reinterpret_cast<std::uintptr_t>(framePointer);
    std::memcpy(&walk.savedFramePointer, framePointer, sizeof(uint64_t));
    std::memcpy(&walk.savedReturn, static_cast<std::byte const*>(framePointer) + 8, sizeof(uint64_t));
}

} // namespace

TEST_CASE("UnwindProbe.frameRecordWalkStripsTheSignedReturnAddress", "[arm64]")
{
    // On every arm64 host: probe runs, and its frame record (what the frame-pointer walkers read on POSIX)
    // holds outer's frame pointer and the return address into outer. A signed probe stores it signed where
    // the CPU and system enable PAC (QEMU_CPU=max does): the walker must strip it before using it.
    if (isoline::platform::ThisPlatform.architecture != isoline::platform::Architecture::Arm64)
        SKIP("the probe is arm64 code");
    auto const& row = UnwindProbeRows[GENERATE(range(std::size_t { 0 }, UnwindProbeRows.size()))];
    CAPTURE(row.name);
    auto const probe = SealedUnwindProbe { unwindProbeCodeOf(row) };
    auto walk = FrameRecordWalk {};
    walkOfThisThread = &walk;
    probe.run(&readFrameRecord);
    walkOfThisThread = nullptr;
    REQUIRE(walk.calls == 1);
    auto const returnAddress = probe.addressOf(probe.code().outerReturnOffset);
    CHECK(probe.strippedReturnAddress(walk.savedReturn) == returnAddress);
    // outer's frame pointer is its stack pointer after its record's push; probe's lies ProbeSaveBytes below.
    CHECK(walk.savedFramePointer - walk.framePointer == isoline::execution::testing::ProbeSaveBytes);
    if (row.signing == ReturnAddressSigning::None)
        CHECK(walk.savedReturn == returnAddress);
    else if (walk.savedReturn == returnAddress)
        WARN("pointer authentication is off on this host: the signed frame's return address is plain");
}

TEST_CASE("UnwindProbe.largeFrameTouchesEveryPageOnAFreshThread", "[arm64]")
{
    // A frame of a page or more probes its stack before it moves sp: on a fresh thread, whose stack Windows
    // commits a guard page at a time, a 64 KiB frame that skipped the guard page would fault in capture.
    if (isoline::platform::ThisPlatform.architecture != isoline::platform::Architecture::Arm64)
        SKIP("the probe is arm64 code");
    auto const row = std::ranges::find_if(UnwindProbeRows, [](auto const& candidate) {
        return isoline::execution::testing::probesTheStack(candidate.allocation);
    });
    REQUIRE(row != UnwindProbeRows.end());
    auto const probe = SealedUnwindProbe { unwindProbeCodeOf(*row) };
    auto walk = FrameRecordWalk {};
    auto thread = std::thread { [&] {
        walkOfThisThread = &walk;
        probe.run(&readFrameRecord);
        walkOfThisThread = nullptr;
    } };
    thread.join();
    CHECK(walk.calls == 1);
    CHECK(walk.savedReturn == probe.addressOf(probe.code().outerReturnOffset));
}
