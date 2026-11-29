// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/WindowsUnwind.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

namespace isoline::compiler
{

namespace
{
    /// UNWIND_INFO's version: 1, no epilogue codes.
    constexpr auto UnwindInfoVersion = uint8_t { 1 };

    /// One 16-bit UNWIND_CODE slot.
    using UnwindSlot = uint16_t;

    /// The column of @p architecture in an UnwindOperationRow.
    [[nodiscard]] std::optional<WindowsUnwindCode> const& columnOf(UnwindOperationRow const& row,
                                                                   platform::Architecture architecture)
    {
        Require(architecture != platform::Architecture::Other);
        return architecture == platform::Architecture::X64 ? row.windowsX64 : row.windowsArm64;
    }

    /// The slots of @p record's code: its operation slot, then its operand, least significant half first.
    void appendCode(std::vector<UnwindSlot>& slots, UnwindRecord const& record, WindowsUnwindCode const& code)
    {
        auto const fitsNarrow = code.narrow.slots == 1 || (record.size / code.narrow.scale) <= 0xffffU;
        Require(fitsNarrow || code.wide.has_value());
        auto const& form = fitsNarrow ? code.narrow : *code.wide;
        Require(record.size % form.scale == 0);
        auto info = uint32_t { 0 };
        switch (form.info)
        {
            case UnwindCodeInfo::Register: info = record.registerNumber; break;
            case UnwindCodeInfo::SmallAllocation:
                Require(record.size >= 8 && record.size <= AllocateSmallLimit && record.size % 8 == 0);
                info = (record.size / 8) - 1;
                break;
            case UnwindCodeInfo::Zero: break;
            case UnwindCodeInfo::One: info = 1; break;
        }
        Require(info <= 0xfU);
        slots.push_back(static_cast<UnwindSlot>(record.prologueOffset | ((form.opcode | (info << 4)) << 8)));
        auto const operand = record.size / form.scale;
        if (form.slots >= 2)
            slots.push_back(static_cast<UnwindSlot>(operand & 0xffffU));
        if (form.slots == 3)
            slots.push_back(static_cast<UnwindSlot>(operand >> 16));
    }

    /// The UNWIND_INFO of @p frame, padded to a whole number of DWORDs.
    [[nodiscard]] std::vector<std::byte> unwindInfoOf(platform::Architecture architecture,
                                                      FrameDescription const& frame,
                                                      std::span<UnwindRecord const> records)
    {
        Require(frame.prologueBytes <= std::numeric_limits<uint8_t>::max());
        auto framePointer = std::optional<UnwindRecord> {};
        auto slots = std::vector<UnwindSlot> {};
        // In reverse prologue order: the order an unwinder undoes them in.
        for (auto const& record: records | std::views::reverse)
        {
            auto const& code = columnOf(unwindOperationRow(record.operation), architecture);
            Require(code.has_value());
            if (record.operation == UnwindOperation::SetFramePointer)
            {
                Require(!framePointer.has_value());
                Require(record.size <= MaximumFramePointerOffset);
                Require(record.size % 16 == 0);
                framePointer = record;
            }
            appendCode(slots, record, *code);
        }
        Require(slots.size() <= std::numeric_limits<uint8_t>::max());
        auto const frameRegister = framePointer ? framePointer->registerNumber : uint8_t { 0 };
        auto const frameOffset = framePointer ? framePointer->size / 16 : uint32_t { 0 };
        Require(frameRegister <= 0xfU);
        auto bytes = std::vector<std::byte> {
            std::byte { UnwindInfoVersion },
            static_cast<std::byte>(frame.prologueBytes),
            static_cast<std::byte>(slots.size()),
            static_cast<std::byte>(frameRegister | (frameOffset << 4)),
        };
        // The array is DWORD-aligned: an odd count takes one slot more, unused.
        if (slots.size() % 2 != 0)
            slots.push_back(0);
        for (auto const slot: slots)
        {
            bytes.push_back(static_cast<std::byte>(slot & 0xffU));
            bytes.push_back(static_cast<std::byte>(slot >> 8));
        }
        return bytes;
    }

    /// Appends @p value, least significant byte first.
    void appendWord(std::vector<std::byte>& bytes, uint32_t value)
    {
        for (auto const shift: { 0U, 8U, 16U, 24U })
            bytes.push_back(static_cast<std::byte>((value >> shift) & 0xffU));
    }
} // namespace

std::vector<std::byte> encodeWindowsUnwindInfo(platform::Architecture architecture,
                                               std::span<FrameDescription const> frames,
                                               std::span<UnwindRecord const> records,
                                               uint32_t tableOffset)
{
    Require(tableOffset % UnwindTableAlignment == 0);
    auto blobs = std::vector<std::byte> {};
    auto blobOffsets = std::vector<uint32_t> {};
    blobOffsets.reserve(frames.size());
    auto previousEnd = uint64_t { 0 };
    for (auto const& frame: frames)
    {
        Require(frame.functionBytes != 0 && frame.functionOffset >= previousEnd);
        previousEnd = uint64_t { frame.functionOffset } + frame.functionBytes;
        Require(uint64_t { frame.firstRecord } + frame.recordCount <= records.size());
        blobOffsets.push_back(static_cast<uint32_t>(blobs.size()));
        auto const info =
            unwindInfoOf(architecture, frame, records.subspan(frame.firstRecord, frame.recordCount));
        blobs.insert(blobs.end(), info.begin(), info.end());
    }
    auto const entriesBytes = uint64_t { RuntimeFunctionBytes } * frames.size();
    Require(uint64_t { tableOffset } + entriesBytes + blobs.size() <= std::numeric_limits<uint32_t>::max());
    auto bytes = std::vector<std::byte> {};
    bytes.reserve(static_cast<std::size_t>(entriesBytes) + blobs.size());
    for (auto const [index, frame]: core::views::enumerate(frames))
    {
        appendWord(bytes, frame.functionOffset);
        appendWord(bytes, frame.functionOffset + frame.functionBytes);
        appendWord(bytes,
                   tableOffset + static_cast<uint32_t>(entriesBytes)
                       + blobOffsets[static_cast<std::size_t>(index)]);
    }
    bytes.insert(bytes.end(), blobs.begin(), blobs.end());
    return bytes;
}

} // namespace isoline::compiler
