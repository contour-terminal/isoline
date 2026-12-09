// SPDX-License-Identifier: Apache-2.0
#include <isoline/object/Structure.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/HostScratch.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/WindowsUnwind.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/object/RegisterFiles.hpp>
#include <isoline/platform/UnwindRegistration.hpp>

namespace isoline::object
{

namespace
{
    using compiler::CompiledCode;
    using compiler::FaultSite;
    using compiler::FrameDescription;
    using compiler::ReturnAddressSigning;
    using compiler::UnwindOperation;
    using compiler::machine::Architecture;
    using compiler::machine::FaultSiteLocationKind;
    using compiler::machine::OperatingSystemAbi;

    /// A rule's outcome: nothing, or the defect it found.
    using Checked = std::expected<void, PayloadError>;

    /// The bytes of a word of the unwind table: its fields are 32-bit, little-endian.
    constexpr auto WordBytes = std::size_t { 4 };

    /// The bytes of a stack slot a FrameSlot location names: the step countdown, 64 bits.
    constexpr auto SlotBytes = int64_t { 8 };

    // ---- per-architecture rows
    // -------------------------------------------------------------------------------

    /// What an unwind blob of the Windows table says about itself: its bytes, and the bytes of the code it
    /// describes where its entry does not say (arm64's .xdata header holds the Function Length).
    struct UnwindBlob
    {
        uint64_t bytes = 0;                         ///< Its bytes, from its header.
        std::optional<uint64_t> functionBytes = {}; ///< The code it describes; none where the entry says.
    };

    /// The little-endian word at @p offset of @p bytes, read with one load; none where it does not fit.
    [[nodiscard]] std::optional<uint32_t> wordAt(std::span<std::byte const> bytes, uint64_t offset) noexcept
    {
        if (offset > bytes.size() || bytes.size() - offset < WordBytes)
            return std::nullopt;
        auto value = uint32_t { 0 };
        std::memcpy(&value, bytes.subspan(offset, WordBytes).data(), WordBytes);
        if constexpr (std::endian::native == std::endian::big)
            value = std::byteswap(value);
        return value;
    }

    /// An x64 UNWIND_INFO at the start of @p blob: version 1 with no flags (no handler, no chained entry),
    /// then CountOfCodes slots of 2 bytes, padded to an even count.
    [[nodiscard]] std::optional<UnwindBlob> x64UnwindInfoAt(std::span<std::byte const> blob) noexcept
    {
        constexpr auto VersionOneNoFlags = uint32_t { 1 };
        return wordAt(blob, 0).and_then([](uint32_t header) -> std::optional<UnwindBlob> {
            if ((header & 0xffU) != VersionOneNoFlags)
                return std::nullopt;
            auto const codes = uint64_t { (header >> 16) & 0xffU };
            return UnwindBlob { .bytes = WordBytes + (2 * (codes + (codes % 2))) };
        });
    }

    /// An arm64 .xdata record at the start of @p blob: version 0 without exception data, its header (extended
    /// where both its counts are 0), its epilogue scopes (none where E packs the only one into the header)
    /// and its code words.
    [[nodiscard]] std::optional<UnwindBlob> arm64UnwindDataAt(std::span<std::byte const> blob) noexcept
    {
        return wordAt(blob, 0).and_then([&](uint32_t header) -> std::optional<UnwindBlob> {
            auto const version = (header >> 18) & 0x3U;
            auto const exceptionData = (header >> 20) & 0x1U;
            if (version != 0 || exceptionData != 0)
                return std::nullopt;
            auto const packedEpilogue = (header >> 21) & 0x1U;
            auto epilogues = uint64_t { (header >> 22) & 0x1fU };
            auto codeWords = uint64_t { (header >> 27) & 0x1fU };
            auto headerBytes = uint64_t { WordBytes };
            if (epilogues == 0 && codeWords == 0)
            {
                auto const extension = wordAt(blob, WordBytes);
                if (!extension)
                    return std::nullopt;
                epilogues = *extension & 0xffffU;
                codeWords = (*extension >> 16) & 0xffU;
                headerBytes += WordBytes;
            }
            auto const scopes = packedEpilogue != 0 ? 0 : epilogues;
            return UnwindBlob { .bytes = headerBytes + ((scopes + codeWords) * WordBytes),
                                .functionBytes = uint64_t { header & 0x3'ffffU } * WordBytes };
        });
    }

    /// The Windows table's entries of @p subject's code, its unwind blobs read by @p BlobAt, inlined into the
    /// walk over them (checkUnwindEntriesWith()).
    template <std::optional<UnwindBlob> (*BlobAt)(std::span<std::byte const> blob) noexcept>
    [[nodiscard]] Checked checkUnwindEntriesWith(StructureSubject const& subject);

    /// What one architecture's code may hold beyond its register files: the return-address signing a frame
    /// may carry under an ABI, and how its Windows unwind table reads.
    struct ArchitectureRow
    {
        Architecture architecture; ///< The architecture; equal to the row's index.
        /// The signing a frame may carry under an ABI besides None.
        ReturnAddressSigning (*signingOf)(OperatingSystemAbi abi) noexcept = nullptr;
        /// Its Windows table's entries checked, with its own unwind blob reader.
        Checked (*checkUnwindEntries)(StructureSubject const& subject) = nullptr;
    };

    /// Every Architecture, at its enumerator's index: x86-64 signs nothing; arm64 as its OS row does.
    constexpr auto ArchitectureRows = std::to_array<ArchitectureRow>({
        { .architecture = Architecture::X64,
          .signingOf = [](OperatingSystemAbi) noexcept { return ReturnAddressSigning::None; },
          .checkUnwindEntries = &checkUnwindEntriesWith<&x64UnwindInfoAt> },
        { .architecture = Architecture::Arm64,
          .signingOf =
              [](OperatingSystemAbi abi) noexcept { return compiler::arm64::hardeningFor(abi).signing; },
          .checkUnwindEntries = &checkUnwindEntriesWith<&arm64UnwindDataAt> },
    });

    static_assert(meta::firstMisplacedRow<compiler::machine::LastArchitecture>(ArchitectureRows,
                                                                               &ArchitectureRow::architecture)
                      == meta::NoMisplacedRow,
                  "ArchitectureRows must hold one row per Architecture, at the index of its enumerator");

    /// Which register file an unwind record's register lies in.
    enum class RecordRegisterFile : uint8_t
    {
        None,    ///< It names no register.
        General, ///< The general registers.
        Vector,  ///< The vector registers.
    };

    /// One UnwindOperation: the register file its record names registers of, and how many, from
    /// registerNumber up (FrameDescription.hpp's descriptions).
    struct OperationRegistersRow
    {
        UnwindOperation operation; ///< The operation; equal to the row's index.
        RecordRegisterFile file;   ///< The file of the registers its record names.
        uint8_t registers = 0;     ///< How many it names: 0, 1, or 2 for a pair.
    };

    /// Every UnwindOperation, at its enumerator's index.
    constexpr auto OperationRegisters = std::to_array<OperationRegistersRow>({
        { .operation = UnwindOperation::PushNonvolatile,
          .file = RecordRegisterFile::General,
          .registers = 1 },
        { .operation = UnwindOperation::SetFramePointer,
          .file = RecordRegisterFile::General,
          .registers = 1 },
        { .operation = UnwindOperation::AllocateSmall, .file = RecordRegisterFile::None },
        { .operation = UnwindOperation::AllocateLarge, .file = RecordRegisterFile::None },
        { .operation = UnwindOperation::SaveXmm128, .file = RecordRegisterFile::Vector, .registers = 1 },
        { .operation = UnwindOperation::SaveFramePointerPair, .file = RecordRegisterFile::None },
        { .operation = UnwindOperation::SaveRegisterPair,
          .file = RecordRegisterFile::General,
          .registers = 2 },
        { .operation = UnwindOperation::SaveFloatPair, .file = RecordRegisterFile::Vector, .registers = 2 },
        { .operation = UnwindOperation::AllocateStack, .file = RecordRegisterFile::None },
        { .operation = UnwindOperation::SignReturnAddress, .file = RecordRegisterFile::None },
        { .operation = UnwindOperation::SaveRegister, .file = RecordRegisterFile::General, .registers = 1 },
        { .operation = UnwindOperation::SaveFloat, .file = RecordRegisterFile::Vector, .registers = 1 },
    });

    static_assert(meta::firstMisplacedRow<compiler::LastUnwindOperation>(OperationRegisters,
                                                                         &OperationRegistersRow::operation)
                      == meta::NoMisplacedRow,
                  "OperationRegisters must hold one row per UnwindOperation, at the index of its enumerator");

    // ---- shared questions
    // --------------------------------------------------------------------------------------

    /// Whether @p offset is where an entry may lie in @p code: past the leading pad, where UBSan's function
    /// check reads before an entry (compiler::LeadingPadBytes), and inside the code.
    [[nodiscard]] bool isEntryOffset(CompiledCode const& code, uint32_t offset) noexcept
    {
        return offset >= compiler::LeadingPadBytes && offset < code.code.size();
    }

    /// Whether every one of @p offsets, ascending, is where an entry may lie in @p code: its first and its
    /// last are.
    [[nodiscard]] bool allEntryOffsets(CompiledCode const& code, std::span<uint32_t const> offsets) noexcept
    {
        return offsets.empty()
               || (isEntryOffset(code, offsets.front()) && isEntryOffset(code, offsets.back()));
    }

    /// Whether @p values strictly ascend.
    [[nodiscard]] bool strictlyAscending(std::span<uint32_t const> values) noexcept
    {
        return std::ranges::adjacent_find(values, std::greater_equal {}) == values.end();
    }

    /// Whether each of @p offsets, ascending, starts one of @p frames, sorted by their start: one merge walk
    /// over both.
    [[nodiscard]] bool allStartFrames(std::span<FrameDescription const> frames,
                                      std::span<uint32_t const> offsets) noexcept
    {
        auto frame = frames.begin();
        for (auto const offset: offsets)
        {
            frame = std::ranges::find_if(frame, frames.end(), [&](FrameDescription const& each) {
                return each.functionOffset >= offset;
            });
            if (frame == frames.end() || frame->functionOffset != offset)
                return false;
        }
        return true;
    }

    /// The end of @p frame, past its last byte; 64-bit, so that it cannot wrap.
    [[nodiscard]] uint64_t endOf(FrameDescription const& frame) noexcept
    {
        return uint64_t { frame.functionOffset } + frame.functionBytes;
    }

    /// The register files of the target @p subject is loaded for.
    [[nodiscard]] RegisterFileRow const& registerFilesOf(StructureSubject const& subject) noexcept
    {
        return object::registerFilesOf(subject.target.architecture);
    }

    // ---- the rules
    // -------------------------------------------------------------------------------------------

    /// One function offset per defined function, strictly ascending, each past the leading pad and inside the
    /// code.
    [[nodiscard]] Checked checkFunctionOffsets(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        if (code.functionOffsets.size() != subject.module.module().functions.size())
            return std::unexpected { PayloadError::CountMismatch };
        if (!strictlyAscending(code.functionOffsets))
            return std::unexpected { PayloadError::NotAscending };
        if (!allEntryOffsets(code, code.functionOffsets))
            return std::unexpected { PayloadError::OffsetOutOfCode };
        return {};
    }

    /// One row per function in every per-function section, and host scratch per imported function.
    [[nodiscard]] Checked checkPerFunctionRows(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const functions = code.functionOffsets.size();
        auto const perFunction = std::to_array<std::size_t>({
            code.adapterOffsets.size(),
            code.frameCosts.size(),
            code.adapterAreaBytes.size(),
        });
        if (std::ranges::any_of(perFunction, [&](std::size_t rows) { return rows != functions; }))
            return std::unexpected { PayloadError::CountMismatch };
        if (code.hostScratchValues.size() != subject.module.module().importedCount(binary::ExternKind::Func))
            return std::unexpected { PayloadError::CountMismatch };
        return {};
    }

    /// The values the module derives, as the compile derived them: each function's frame cost
    /// (validate::ValidatedModule::frameCost(), which also bounds the frame a fault site's slot may lie in),
    /// whether it involves wide values (compiler::wideValuesOf(), which picks the frame rule's rate), whether
    /// it reloads its context after every call (compiler::translation::contextReloadOf(), which decides its
    /// frames' context slot and its internal convention), and each imported function's host scratch
    /// (compiler::hostScratchCellsOf()).
    [[nodiscard]] Checked checkModuleValues(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const& validated = subject.module;
        auto const derivedCosts =
            std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(code.frameCosts.size()))
            | std::views::transform([&](uint32_t index) { return validated.frameCost(index); });
        if (!std::ranges::equal(code.frameCosts, derivedCosts))
            return std::unexpected { PayloadError::ValueMismatch };
        if (code.wideValues != compiler::wideValuesOf(validated)
            || code.contextReload != compiler::translation::contextReloadOf(validated))
            return std::unexpected { PayloadError::ValueMismatch };
        auto const& module = validated.module();
        // Not const: a filter_view caches its begin.
        auto derivedScratch = module.imports | std::views::filter([](binary::Import const& entry) {
                                  return entry.kind == binary::ExternKind::Func;
                              })
                              | std::views::transform([&](binary::Import const& entry) {
                                    return compiler::hostScratchCellsOf(module.types[entry.typeIndex]);
                                });
        if (!std::ranges::equal(code.hostScratchValues, derivedScratch))
            return std::unexpected { PayloadError::ValueMismatch };
        return {};
    }

    /// The adapters, strictly ascending; the trampoline and the adapters past the leading pad, the trap exit
    /// inside the code; and the entries in code order: the functions, the trampoline, the adapters.
    [[nodiscard]] Checked checkEntryOffsets(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        if (!strictlyAscending(code.adapterOffsets))
            return std::unexpected { PayloadError::NotAscending };
        if (!allEntryOffsets(code, code.adapterOffsets) || !isEntryOffset(code, code.trampolineOffset)
            || code.trapExitOffset >= code.code.size())
            return std::unexpected { PayloadError::OffsetOutOfCode };
        if ((!code.functionOffsets.empty() && code.functionOffsets.back() >= code.trampolineOffset)
            || (!code.adapterOffsets.empty() && code.adapterOffsets.front() <= code.trampolineOffset))
            return std::unexpected { PayloadError::NotAscending };
        return {};
    }

    /// The call targets: the trampoline's entry alone, on CallTargetAlignment, as sealing the code requires
    /// (execution::sealRequestOf(), PlatformCodeMemory::seal()).
    [[nodiscard]] Checked checkCallTargets(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        if (code.callTargets.size() != 1 || code.callTargets.front() != code.trampolineOffset
            || code.trampolineOffset % compiler::CallTargetAlignment != 0)
            return std::unexpected { PayloadError::CallTargetNotAnEntry };
        return {};
    }

    /// Whether every frame of @p code starts an entry or is a function's entry-poll frame: the compiler opens
    /// one frame per function, per adapter and for the trampoline, and at most one more, last in the
    /// function's range and unsigned, for the slow path of a FunctionEntry poll (the frames' only other
    /// source). No adapter and not the trampoline has one, and none lies before the first entry. Each
    /// entry starting a frame is allStartFrames()'s to say.
    [[nodiscard]] bool onlyEntriesAndPollFramesStart(compiler::CompiledCode const& code) noexcept
    {
        auto pollFrameAllowed = false; // after a function's own frame, before the next entry's
        for (auto const& frame: code.frames)
        {
            auto const isFunction = std::ranges::binary_search(code.functionOffsets, frame.functionOffset);
            if (isFunction || frame.functionOffset == code.trampolineOffset
                || std::ranges::binary_search(code.adapterOffsets, frame.functionOffset))
            {
                pollFrameAllowed = isFunction;
                continue;
            }
            if (!pollFrameAllowed || frame.signing != ReturnAddressSigning::None)
                return false;
            pollFrameAllowed = false;
        }
        return true;
    }

    /// One frame's own claims: not empty, its prologue within it, its records within the record table, and
    /// its signing one the target's ABI uses.
    [[nodiscard]] Checked checkFrame(StructureSubject const& subject, FrameDescription const& frame)
    {
        auto const& code = subject.code;
        if (frame.functionBytes == 0 || frame.prologueBytes > frame.functionBytes)
            return std::unexpected { PayloadError::FrameMismatch };
        if (uint64_t { frame.firstRecord } + frame.recordCount > code.unwindRecords.size())
            return std::unexpected { PayloadError::RecordOutOfRange };
        auto const allowed =
            ArchitectureRows[std::to_underlying(subject.target.architecture)].signingOf(subject.target.abi);
        if (frame.signing != ReturnAddressSigning::None && frame.signing != allowed)
            return std::unexpected { PayloadError::SigningNotAllowed };
        return {};
    }

    /// The frames: each valid on its own, sorted and contiguous (so disjoint) from the leading pad's end,
    /// ending at the code's end or within the unwind table's alignment pad before it; each function, adapter
    /// and the trampoline starting one, no other but a function's entry-poll frame, and the trap exit inside
    /// the trampoline's.
    [[nodiscard]] Checked checkFrames(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const& frames = code.frames;
        // Contiguous from the leading pad's end: the first frame starts there (CompiledCode::frames).
        auto end = uint64_t { compiler::LeadingPadBytes };
        if (frames.empty())
            return std::unexpected { PayloadError::FrameMismatch };
        for (auto const& frame: frames)
        {
            if (frame.functionOffset != end || endOf(frame) > code.code.size())
                return std::unexpected { PayloadError::FrameMismatch };
            if (auto const checked = checkFrame(subject, frame); !checked)
                return checked;
            end = endOf(frame);
        }
        auto const tableStart =
            code.unwindTableBytes == 0 ? uint64_t { code.code.size() } : code.unwindTableOffset;
        if (end > tableStart || tableStart - end >= compiler::UnwindTableAlignment)
            return std::unexpected { PayloadError::FrameMismatch };
        if (code.unwindTableBytes == 0 && end != code.code.size())
            return std::unexpected { PayloadError::FrameMismatch };
        if (!allStartFrames(frames, code.functionOffsets) || !allStartFrames(frames, code.adapterOffsets))
            return std::unexpected { PayloadError::FrameMismatch };
        if (!onlyEntriesAndPollFramesStart(code))
            return std::unexpected { PayloadError::FrameMismatch };
        auto const trampoline =
            std::ranges::lower_bound(frames, code.trampolineOffset, {}, &FrameDescription::functionOffset);
        if (trampoline == frames.end() || trampoline->functionOffset != code.trampolineOffset
            || code.trapExitOffset < code.trampolineOffset || code.trapExitOffset >= endOf(*trampoline))
            return std::unexpected { PayloadError::FrameMismatch };
        return {};
    }

    /// Whether @p site's step countdown, in a slot of its function's frame, lies within that frame: no
    /// further below or above the frame pointer than the target's frame rule lets the function's frame span,
    /// its cost the module's (checkModuleValues()).
    [[nodiscard]] bool slotWithinFrame(StructureSubject const& subject, FaultSite const& site)
    {
        auto const& code = subject.code;
        auto const& offsets = code.functionOffsets;
        auto const next = std::ranges::upper_bound(offsets, site.codeOffset);
        if (next == offsets.begin())
            return false;
        auto const end = next == offsets.end() ? code.trampolineOffset : *next;
        auto const* const backend = compiler::machine::targetRowOf(subject.target.architecture);
        if (site.codeOffset >= end || backend == nullptr)
            return false;
        auto const function = static_cast<std::size_t>(next - offsets.begin()) - 1;
        auto const frameBytes = compiler::machine::maximumFrameBytes(
            backend->frameRule, code.frameCosts[function], code.wideValues);
        auto const displacement = int64_t { site.stepCountdown.frameDisplacement };
        return std::cmp_less_equal(-displacement, frameBytes)
               && std::cmp_less_equal(displacement + SlotBytes, frameBytes);
    }

    /// One FaultSiteLocationKind: whether a step countdown there is where the fault handler may read it.
    struct CountdownRow
    {
        FaultSiteLocationKind kind; ///< The kind; equal to the row's index.
        /// Nothing where the fault handler may read the countdown of the site there; else the defect.
        Checked (*check)(StructureSubject const& subject, FaultSite const& site) = nullptr;
    };

    /// Every FaultSiteLocationKind, at its enumerator's index: the execution state is always readable, a
    /// register must lie in the general file the handler reads it from, a frame slot within its frame.
    constexpr auto CountdownRows = std::to_array<CountdownRow>({
        { .kind = FaultSiteLocationKind::ExecutionState,
          .check = [](StructureSubject const&, FaultSite const&) -> Checked { return {}; } },
        { .kind = FaultSiteLocationKind::Register,
          .check = [](StructureSubject const& subject, FaultSite const& site) -> Checked {
              if (site.stepCountdown.registerNumber >= registerFilesOf(subject).generalRegisters)
                  return std::unexpected { PayloadError::RegisterOutOfRange };
              return {};
          } },
        { .kind = FaultSiteLocationKind::FrameSlot,
          .check = [](StructureSubject const& subject, FaultSite const& site) -> Checked {
              if (!slotWithinFrame(subject, site))
                  return std::unexpected { PayloadError::SlotOutOfFrame };
              return {};
          } },
    });

    static_assert(
        meta::firstMisplacedRow<compiler::machine::LastFaultSiteLocationKind>(CountdownRows,
                                                                              &CountdownRow::kind)
            == meta::NoMisplacedRow,
        "CountdownRows must hold one row per FaultSiteLocationKind, at the index of its enumerator");

    /// The fault sites strictly ascending by offset, each inside a frame (the frames are contiguous: from the
    /// first's start to the last's end), on a memory of the module, its step countdown where the fault
    /// handler may read it.
    [[nodiscard]] Checked checkFaultSites(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const& sites = code.faultSites;
        if (sites.empty())
            return {};
        if (std::ranges::adjacent_find(sites, std::greater_equal {}, &FaultSite::codeOffset) != sites.end())
            return std::unexpected { PayloadError::NotAscending };
        if (sites.front().codeOffset < code.frames.front().functionOffset
            || sites.back().codeOffset >= endOf(code.frames.back()))
            return std::unexpected { PayloadError::OffsetOutOfCode };
        auto const& module = subject.module.module();
        auto const memories = module.importedCount(binary::ExternKind::Memory) + module.memories.size();
        for (auto const& site: sites)
        {
            if (site.memory >= memories)
                return std::unexpected { PayloadError::MemoryOutOfRange };
            if (auto const countdown =
                    CountdownRows[std::to_underlying(site.stepCountdown.kind)].check(subject, site);
                !countdown)
                return countdown;
        }
        return {};
    }

    /// Each frame's records: its own, within its prologue, naming registers inside the target's files.
    [[nodiscard]] Checked checkUnwindRecords(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const& files = registerFilesOf(subject);
        for (auto const index: std::views::iota(std::size_t { 0 }, code.frames.size()))
        {
            auto const& frame = code.frames[index];
            for (auto const& record:
                 std::span { code.unwindRecords }.subspan(frame.firstRecord, frame.recordCount))
            {
                if (record.function != index || record.prologueOffset > frame.prologueBytes)
                    return std::unexpected { PayloadError::RecordOutOfRange };
                auto const& named = OperationRegisters[std::to_underlying(record.operation)];
                auto const file =
                    named.file == RecordRegisterFile::Vector ? files.vectorRegisters : files.generalRegisters;
                if (named.registers != 0 && uint32_t { record.registerNumber } + named.registers > file)
                    return std::unexpected { PayloadError::RegisterOutOfRange };
            }
        }
        return {};
    }

    /// The Windows table's RUNTIME_FUNCTION entries, read field by field as RtlAddFunctionTable hands them to
    /// the OS unwinder: as many as the first one's unwind data says (platform::functionTableEntryCount(),
    /// which the registration counts them with), each unwind blob DWORD-aligned past the entries and whole
    /// inside the table, and the entries' ranges, strictly ascending, tiling the frames exactly: each frame
    /// one entry, or several consecutive fragments.
    template <std::optional<UnwindBlob> (*BlobAt)(std::span<std::byte const> blob) noexcept>
    Checked checkUnwindEntriesWith(StructureSubject const& subject)
    {
        constexpr auto Invalid = std::unexpected { PayloadError::UnwindEntryInvalid };
        auto const& code = subject.code;
        auto const tableStart = uint64_t { code.unwindTableOffset };
        auto const table = std::span { code.code }.subspan(code.unwindTableOffset, code.unwindTableBytes);
        auto const layout = platform::functionEntryLayoutOf(
            compiler::machine::platformArchitectureOf(subject.target.architecture));
        auto const count = platform::functionTableEntryCount(tableStart, table, layout);
        if (!count)
            return Invalid;
        auto const entriesBytes = uint64_t { *count } * layout.bytes;

        auto const& frames = code.frames;
        auto frame = frames.begin();
        auto next = uint64_t { frames.front().functionOffset };
        for (auto const offset:
             std::views::iota(uint64_t { 0 }, uint64_t { *count })
                 | std::views::transform([&](uint64_t index) { return index * layout.bytes; }))
        {
            auto const entry = table.subspan(offset, layout.bytes);
            auto const begin = wordAt(entry, 0);
            auto const unwindData = wordAt(entry, layout.unwindDataOffset);
            if (!begin || !unwindData || *unwindData % compiler::UnwindTableAlignment != 0
                || *unwindData < tableStart + entriesBytes || *unwindData >= tableStart + table.size())
                return Invalid;
            auto const blob = table.subspan(*unwindData - tableStart);
            auto const described = BlobAt(blob);
            if (!described || described->bytes > blob.size())
                return Invalid;
            auto end = uint64_t { *begin } + described->functionBytes.value_or(0);
            if (layout.endAddressOffset)
            {
                auto const endAddress = wordAt(entry, *layout.endAddressOffset);
                if (!endAddress)
                    return Invalid; // uncovered(unwind-entry-field)
                end = *endAddress;
            }
            if (frame == frames.end() || *begin != next || end <= *begin || end > endOf(*frame))
                return Invalid;
            next = end;
            if (end == endOf(*frame))
            {
                ++frame;
                if (frame != frames.end())
                    next = frame->functionOffset;
            }
        }
        if (frame != frames.end())
            return Invalid;
        return {};
    }

    /// The unwind table: present exactly where the target's ABI registers one (at offset 0 where none),
    /// the code's last bytes (the compiler emits nothing after it), DWORD-aligned, and its entries
    /// well-formed. That it overlaps no frame checkFrames() ensures.
    [[nodiscard]] Checked checkUnwindTable(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const present = code.unwindTableBytes != 0;
        auto const registered =
            compiler::unwindTableFormatOf(subject.target) == compiler::UnwindTableFormat::Windows;
        if (present != registered)
            return std::unexpected { PayloadError::UnwindTableUnexpected };
        if (!present)
        {
            if (code.unwindTableOffset != 0)
                return std::unexpected { PayloadError::TableOutsideCode };
            return {};
        }
        if (uint64_t { code.unwindTableOffset } + code.unwindTableBytes != code.code.size()
            || code.unwindTableOffset % compiler::UnwindTableAlignment != 0)
            return std::unexpected { PayloadError::TableOutsideCode };
        return ArchitectureRows[std::to_underlying(subject.target.architecture)].checkUnwindEntries(subject);
    }

    /// The data runs, in offset order, disjoint and inside the code; with a Windows table, the last one is
    /// the table and the pad before it, from the frames' end to the code's (CodeMap's and CodeDump's
    /// reading).
    [[nodiscard]] Checked checkDataRanges(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const& ranges = code.dataRanges;
        auto end = uint64_t { 0 };
        for (auto const& range: ranges)
        {
            if (range.offset < end)
                return std::unexpected { PayloadError::NotAscending };
            end = uint64_t { range.offset } + range.size;
            if (end > code.code.size())
                return std::unexpected { PayloadError::OffsetOutOfCode };
        }
        if (code.unwindTableBytes == 0)
            return {};
        if (ranges.empty() || ranges.back().offset != endOf(code.frames.back()) || end != code.code.size())
            return std::unexpected { PayloadError::TableOutsideCode };
        return {};
    }

    /// The values the target derives, as the compile took them from it: the landing pads its code carries,
    /// and each entry adapter's area beyond the entry overhead, which an entry checks against the native
    /// stack limit (one derivation per function type).
    [[nodiscard]] Checked checkTargetValues(StructureSubject const& subject)
    {
        constexpr auto Mismatch = std::unexpected { PayloadError::ValueMismatch };
        if (compiler::machine::targetRowOf(subject.target.architecture) == nullptr)
            return Mismatch; // uncovered(no-backend): none of this build derives them.
        auto const created = compiler::machine::createTarget(subject.target);
        if (!created)
            return Mismatch;
        auto const& target = **created;
        auto const& code = subject.code;
        if (code.branchTargets != target.branchTargets())
            return Mismatch;
        auto const& module = subject.module.module();
        auto areas = std::vector<std::optional<uint64_t>>(module.types.size());
        for (auto const [function, typeIndex]: core::views::enumerate(module.functions))
        {
            auto& area = areas[typeIndex];
            if (!area)
                area = target.entryAdapterAreaBytes(module.types[typeIndex]);
            if (code.adapterAreaBytes[static_cast<std::size_t>(function)] != *area)
                return Mismatch;
        }
        return {};
    }

    /// No exception records: every exception section empty and every frame's spill range zero. An interim
    /// rule until P5b's D19 checks land (Task 17), which replace it: until then nothing vouches for the
    /// records' contents (a handler its own parent, a slot outside its frame), so the unwinder must never
    /// read any. No compile writes any before exception handling compiles, so nothing legitimate is refused.
    [[nodiscard]] Checked checkExceptionRecords(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const sectionsEmpty = code.exceptionSites.empty() && code.handlers.empty()
                                   && code.catches.empty() && code.landingPads.empty()
                                   && code.stackMaps.empty() && code.stackMapSlots.empty();
        auto const spills = std::ranges::any_of(code.frames, [](FrameDescription const& frame) {
            return frame.spillOffset != 0 || frame.spillBytes != 0;
        });
        if (!sectionsEmpty || spills)
            return std::unexpected { PayloadError::ExceptionRecordsUnchecked };
        return {};
    }

    /// Every rule, in the order they run: counts and offsets first, which the later rules index by.
    constexpr auto StructureRules = std::to_array<StructureRule>({
        { .name = "function-offsets", .check = &checkFunctionOffsets },
        { .name = "per-function-rows", .check = &checkPerFunctionRows },
        { .name = "module-values", .check = &checkModuleValues },
        { .name = "entry-offsets", .check = &checkEntryOffsets },
        { .name = "call-targets", .check = &checkCallTargets },
        { .name = "frames", .check = &checkFrames },
        { .name = "fault-sites", .check = &checkFaultSites },
        { .name = "unwind-records", .check = &checkUnwindRecords },
        { .name = "unwind-table", .check = &checkUnwindTable },
        { .name = "data-ranges", .check = &checkDataRanges },
        { .name = "target-values", .check = &checkTargetValues },
        { .name = "exception-records", .check = &checkExceptionRecords },
    });
} // namespace

std::span<StructureRule const> structureRules() noexcept
{
    return StructureRules;
}

std::expected<void, PayloadError> checkStructure(compiler::CompiledCode const& code,
                                                 validate::ValidatedModule const& module,
                                                 compiler::machine::TargetDescription const& target)
{
    auto const subject = StructureSubject { .code = code, .module = module, .target = target };
    for (auto const& rule: StructureRules)
        if (auto const checked = rule.check(subject); !checked)
            return checked;
    return {};
}

} // namespace isoline::object
