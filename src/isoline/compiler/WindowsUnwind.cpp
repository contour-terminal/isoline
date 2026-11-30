// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/WindowsUnwind.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/platform/UnwindRegistration.hpp>

namespace isoline::compiler
{

namespace
{
    /// What part of a frame one RUNTIME_FUNCTION covers: Windows arm64 splits a frame longer than an .xdata
    /// header's Function Length holds into fragments ("ARM64 exception handling", "Function fragments").
    enum class FrameFragment : uint8_t
    {
        Prologue,     ///< The frame's start, its prologue with it (the whole frame where it fits one entry).
        Continuation, ///< Past the prologue: entered with the frame built, a phantom prologue describes it.
    };

    /// UNWIND_INFO's version: 1, no epilogue codes.
    constexpr auto UnwindInfoVersion = uint8_t { 1 };

    /// One 16-bit UNWIND_CODE slot.
    using UnwindSlot = uint16_t;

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

    /// The x64 UNWIND_INFO of @p frame, padded to a whole number of DWORDs.
    [[nodiscard]] std::vector<std::byte> x64UnwindInfoOf(FrameDescription const& frame,
                                                         std::span<UnwindRecord const> records,
                                                         FrameFragment /*fragment*/)
    {
        // x64 frames are never split (WindowsUnwindFormats): every one is its own Prologue fragment.
        Require(frame.prologueBytes <= std::numeric_limits<uint8_t>::max());
        auto framePointer = std::optional<UnwindRecord> {};
        auto slots = std::vector<UnwindSlot> {};
        // In reverse prologue order: the order an unwinder undoes them in.
        for (auto const& record: records | std::views::reverse)
        {
            auto const& code = unwindOperationRow(record.operation).windowsX64;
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

    /// The bytes of one arm64 prologue instruction.
    constexpr auto Arm64InstructionBytes = uint32_t { 4 };

    /// The largest field of an .xdata header: Function Length, in instructions (18 bits).
    constexpr auto MaximumArm64FunctionWords = (uint32_t { 1 } << 18) - 1;

    /// The most code words the header's own field counts (5 bits); past it the extension word does.
    constexpr auto MaximumArm64HeaderCodeWords = uint32_t { 31 };

    /// The most code words an .xdata record holds (the extension word's 8 bits).
    constexpr auto MaximumArm64CodeWords = uint32_t { 255 };

    /// The value @p record puts into @p form's fields; none where it does not fit them.
    [[nodiscard]] std::optional<uint32_t> arm64CodeOf(Arm64UnwindForm const& form, UnwindRecord const& record)
    {
        if (record.size % form.scale != 0 || record.size / form.scale < form.bias)
            return std::nullopt;
        auto const size = (record.size / form.scale) - form.bias;
        if (size >= (uint64_t { 1 } << form.sizeBits))
            return std::nullopt;
        auto code = form.pattern | (size << form.sizeShift);
        if (form.registerUse == Arm64RegisterUse::Field)
        {
            if (record.registerNumber < form.registerBase)
                return std::nullopt;
            auto const index = uint32_t { record.registerNumber } - form.registerBase;
            if (index >= (uint32_t { 1 } << form.registerBits))
                return std::nullopt;
            code |= index << form.registerShift;
        }
        return code;
    }

    /// Appends @p record's arm64 code: the first of its forms it fits, big-endian.
    void appendArm64Code(std::vector<std::byte>& codes, UnwindRecord const& record)
    {
        auto const& code = unwindOperationRow(record.operation).windowsArm64;
        Require(code.has_value());
        auto value = std::optional<uint32_t> {};
        auto bytes = uint32_t { 0 };
        for (auto const& form: std::span { code->forms }.first(code->formCount))
        {
            if (value)
                break;
            value = arm64CodeOf(form, record);
            bytes = form.bytes;
        }
        // A form holds the record's register and size.
        Require(value.has_value());
        for (auto const index: std::views::iota(uint32_t { 0 }, bytes))
            codes.push_back(static_cast<std::byte>((*value >> (8 * (bytes - 1 - index))) & 0xffU));
    }

    /// The arm64 .xdata record of @p frame: its header, no epilogue scope, and its codes, padded to a whole
    /// number of words with nops. A Continuation fragment's codes are its frame's phantom prologue.
    [[nodiscard]] std::vector<std::byte> arm64UnwindInfoOf(FrameDescription const& frame,
                                                           std::span<UnwindRecord const> records,
                                                           FrameFragment fragment)
    {
        Require(frame.functionBytes % Arm64InstructionBytes == 0);
        Require(frame.functionBytes / Arm64InstructionBytes <= MaximumArm64FunctionWords);
        Require(frame.prologueBytes % Arm64InstructionBytes == 0);
        auto codes = std::vector<std::byte> {};
        if (!records.empty() && (fragment == FrameFragment::Continuation || frame.prologueBytes == 0))
        {
            // Built before the range (a fragment past its frame's prologue, or a range entered with its frame
            // built): a phantom prologue, which the leading end_c gives no instructions. A nop instruction
            // describes nothing, so the phantom has none.
            codes.push_back(Arm64UnwindEndChained);
            for (auto const& record: records | std::views::reverse)
            {
                Require(fragment == FrameFragment::Continuation || record.prologueOffset == 0);
                appendArm64Code(codes, record);
            }
        }
        else
        {
            // One code per prologue instruction, the last one first (the order an unwinder undoes them in);
            // a nop for an instruction no record names.
            auto next = records.rbegin();
            for (auto const instruction:
                 std::views::iota(uint32_t { 0 }, frame.prologueBytes / Arm64InstructionBytes)
                     | std::views::reverse)
            {
                auto const end = (instruction + 1) * Arm64InstructionBytes;
                if (next != records.rend() && next->prologueOffset == end)
                    appendArm64Code(codes, *next++);
                else
                    codes.push_back(Arm64UnwindNop);
            }
            // Every record named an instruction of the prologue, in ascending order.
            Require(next == records.rend());
        }
        codes.push_back(Arm64UnwindEnd);
        while (codes.size() % sizeof(uint32_t) != 0)
            codes.push_back(Arm64UnwindNop);
        auto const codeWords = static_cast<uint32_t>(codes.size() / sizeof(uint32_t));
        Require(codeWords <= MaximumArm64CodeWords);
        auto const functionWords = frame.functionBytes / Arm64InstructionBytes;
        auto bytes = std::vector<std::byte> {};
        // Vers 0, X 0 (no handler), E 0 and Epilog Count 0: no epilogue scopes.
        if (codeWords <= MaximumArm64HeaderCodeWords)
            appendWord(bytes, functionWords | (codeWords << 27));
        else
        {
            appendWord(bytes, functionWords);
            appendWord(bytes, codeWords << 16);
        }
        bytes.insert(bytes.end(), codes.begin(), codes.end());
        return bytes;
    }

    /// One Windows architecture's format: its RUNTIME_FUNCTION and its unwind blob.
    struct WindowsUnwindFormatRow
    {
        platform::Architecture architecture = platform::Architecture::X64; ///< The architecture.
        /// Its blob of a fragment of a frame and the frame's records.
        std::vector<std::byte> (*blobOf)(FrameDescription const&,
                                         std::span<UnwindRecord const>,
                                         FrameFragment) = nullptr;
        /// The most bytes one RUNTIME_FUNCTION covers; a longer frame is split into fragments.
        uint32_t maximumFragmentBytes = std::numeric_limits<uint32_t>::max();
    };

    /// Every Windows architecture's format: x64's entry holds a 32-bit EndAddress, arm64's .xdata header an
    /// 18-bit Function Length in instructions.
    constexpr auto WindowsUnwindFormats = std::to_array<WindowsUnwindFormatRow>({
        { .architecture = platform::Architecture::X64,
          .blobOf = &x64UnwindInfoOf,
          .maximumFragmentBytes = std::numeric_limits<uint32_t>::max() },
        { .architecture = platform::Architecture::Arm64,
          .blobOf = &arm64UnwindInfoOf,
          .maximumFragmentBytes = MaximumArm64FunctionWords * Arm64InstructionBytes },
    });

    /// Whether @p frame signs its return address exactly when one of its @p records is the signing
    /// instruction: the flag names the key, the record the instruction an unwinder strips after.
    [[nodiscard]] bool signingAgrees(FrameDescription const& frame, std::span<UnwindRecord const> records)
    {
        auto const signingRecords =
            std::ranges::count(records, UnwindOperation::SignReturnAddress, &UnwindRecord::operation);
        return signingRecords == (frame.signing == ReturnAddressSigning::None ? 0 : 1);
    }

    /// Writes @p value at @p offset of @p bytes, least significant byte first.
    void putWord(std::span<std::byte> bytes, uint32_t offset, uint32_t value)
    {
        for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 4 }))
            bytes[offset + index] = static_cast<std::byte>((value >> (8 * index)) & 0xffU);
    }
} // namespace

std::vector<std::byte> encodeWindowsUnwindInfo(platform::Architecture architecture,
                                               std::span<FrameDescription const> frames,
                                               std::span<UnwindRecord const> records,
                                               uint32_t tableOffset)
{
    Require(tableOffset % UnwindTableAlignment == 0);
    auto const format =
        std::ranges::find(WindowsUnwindFormats, architecture, &WindowsUnwindFormatRow::architecture);
    Require(format != WindowsUnwindFormats.end());
    auto const entry = platform::functionEntryLayoutOf(architecture);
    auto blobs = std::vector<std::byte> {};
    auto blobOffsets = std::vector<uint32_t> {};
    auto fragments = std::vector<FrameDescription> {};
    fragments.reserve(frames.size());
    blobOffsets.reserve(frames.size());
    auto previousEnd = uint64_t { 0 };
    for (auto const& frame: frames)
    {
        Require(frame.functionBytes != 0 && frame.functionOffset >= previousEnd);
        previousEnd = uint64_t { frame.functionOffset } + frame.functionBytes;
        Require(uint64_t { frame.firstRecord } + frame.recordCount <= records.size());
        auto const own = records.subspan(frame.firstRecord, frame.recordCount);
        Require(signingAgrees(frame, own));
        // One entry per fragment: the first holds the prologue, each later one a phantom prologue.
        auto const maximum = uint64_t { format->maximumFragmentBytes };
        auto const fragmentCount = static_cast<uint32_t>((frame.functionBytes + maximum - 1) / maximum);
        for (auto const index: std::views::iota(uint32_t { 0 }, fragmentCount))
        {
            auto const start = static_cast<uint32_t>(index * maximum);
            auto fragment = frame;
            fragment.functionOffset += start;
            fragment.functionBytes =
                static_cast<uint32_t>(std::min(maximum, uint64_t { frame.functionBytes - start }));
            fragments.push_back(fragment);
            blobOffsets.push_back(static_cast<uint32_t>(blobs.size()));
            auto const info = format->blobOf(
                fragment, own, index == 0 ? FrameFragment::Prologue : FrameFragment::Continuation);
            blobs.insert(blobs.end(), info.begin(), info.end());
        }
    }
    auto const entriesBytes = uint64_t { entry.bytes } * fragments.size();
    Require(uint64_t { tableOffset } + entriesBytes + blobs.size() <= std::numeric_limits<uint32_t>::max());
    auto bytes = std::vector<std::byte>(static_cast<std::size_t>(entriesBytes));
    for (auto const [index, frame]: core::views::enumerate(fragments))
    {
        auto const at =
            std::span { bytes }.subspan(static_cast<std::size_t>(index) * entry.bytes, entry.bytes);
        putWord(at, 0, frame.functionOffset);
        if (entry.endAddressOffset)
            putWord(at, *entry.endAddressOffset, frame.functionOffset + frame.functionBytes);
        putWord(at,
                entry.unwindDataOffset,
                tableOffset + static_cast<uint32_t>(entriesBytes)
                    + blobOffsets[static_cast<std::size_t>(index)]);
    }
    bytes.insert(bytes.end(), blobs.begin(), blobs.end());
    return bytes;
}

} // namespace isoline::compiler
