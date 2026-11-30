// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/WindowsUnwind.hpp>
#include <isoline/execution/testing/UnwindProbeCode.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/UnwindRegistration.hpp>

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

/// The arm64 instruction @p record describes, as a prologue emitter spells it: the replay a frame's code
/// must match. Literal encodings (the Arm ARM), apart from UnwindProbeCode's own encoder.
[[nodiscard]] uint32_t instructionOf(UnwindRecord const& record)
{
    auto const imm7 = [](int64_t offset) {
        return (static_cast<uint32_t>(offset / 8) & 0x7fU) << 15;
    };
    auto const reg = uint32_t { record.registerNumber };
    switch (record.operation)
    {
        case UnwindOperation::SignReturnAddress: return 0xd503'233f; // paciasp
        case UnwindOperation::SaveFramePointerPair:                  // stp x29, x30, [sp, #-size]!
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
    // exactly at its prologueBytes; the frames cover the code they describe. P6 adds its encoder's output as
    // rows here.
    auto const& row = UnwindProbeRows[GENERATE(range(std::size_t { 0 }, UnwindProbeRows.size()))];
    CAPTURE(row.name);
    auto const probe = unwindProbeCodeOf(row);
    REQUIRE(probe.frames.size() == 2);
    auto const code = std::span<std::byte const> { probe.code };
    for (auto const& frame: probe.frames)
    {
        CAPTURE(frame.functionOffset);
        auto const records = std::span { probe.records }.subspan(frame.firstRecord, frame.recordCount);
        CHECK(frame.prologueBytes == 4 * records.size());
        for (auto const [index, record]: core::views::enumerate(records))
        {
            CAPTURE(index);
            CHECK(record.prologueOffset == 4 * (index + 1));
            CHECK(wordAt(code, frame.functionOffset + record.prologueOffset - 4) == instructionOf(record));
        }
        CHECK(frame.signing
              == (records.front().operation == UnwindOperation::SignReturnAddress
                      ? row.signing
                      : isoline::compiler::ReturnAddressSigning::None));
    }
    CHECK(probe.frames[0].functionOffset == probe.outerOffset);
    CHECK(probe.frames[1].functionOffset == probe.probeOffset);
    CHECK(probe.frames[0].functionOffset + probe.frames[0].functionBytes <= probe.frames[1].functionOffset);
    CHECK(probe.frames[1].functionOffset + probe.frames[1].functionBytes <= probe.unwindTableOffset);
    // Known words: the frame record's push and the frame pointer.
    CHECK(wordAt(code, probe.outerOffset) == 0xa9b6'7bfd);     // stp x29, x30, [sp, #-160]!
    CHECK(wordAt(code, probe.outerOffset + 4) == 0x9100'03fd); // mov x29, sp
}

TEST_CASE("UnwindProbe.tableDescribesBothFrames")
{
    // Two 8-byte entries, then their .xdata; the probe's codes end in pac_sign_lr, end where it signs.
    auto const& row = UnwindProbeRows[GENERATE(range(std::size_t { 0 }, UnwindProbeRows.size()))];
    CAPTURE(row.name);
    auto const probe = unwindProbeCodeOf(row);
    auto const code = std::span<std::byte const> { probe.code };
    auto const table = code.subspan(probe.unwindTableOffset);
    auto const region =
        isoline::platform::Region { .base = const_cast<std::byte*>(code.data()), .bytes = code.size() };
    CHECK(isoline::platform::functionTableEntryCount(region, table, isoline::platform::Arm64FunctionEntry)
          == 2U);
    CHECK(wordAt(table, 0) == probe.outerOffset);
    CHECK(wordAt(table, 8) == probe.probeOffset);
    auto const xdata = wordAt(table, 12);
    auto const header = wordAt(code, xdata);
    CHECK((header & 0x3ffffU) == probe.frames[1].functionBytes / 4);
    auto const codes = code.subspan(xdata + 4, std::size_t { 4 } * (header >> 27));
    auto const end = std::ranges::find(codes, isoline::compiler::Arm64UnwindEnd);
    REQUIRE(end != codes.end());
    auto const signs = row.signing != isoline::compiler::ReturnAddressSigning::None;
    CHECK((*(end - 1) == std::byte { 0xfc }) == signs);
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
    CHECK(isoline::execution::testing::strippedReturnAddress(walk.savedReturn) == returnAddress);
    // outer's frame pointer is its stack pointer after its record's push; probe's lies ProbeSaveBytes below.
    CHECK(walk.savedFramePointer - walk.framePointer == isoline::execution::testing::ProbeSaveBytes);
    if (row.signing == isoline::compiler::ReturnAddressSigning::None)
        CHECK(walk.savedReturn == returnAddress);
    else if (walk.savedReturn == returnAddress)
        WARN("pointer authentication is off on this host: the signed frame's return address is plain");
}
