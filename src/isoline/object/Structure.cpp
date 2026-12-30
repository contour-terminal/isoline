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
#include <iterator>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/HostScratch.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/WindowsUnwind.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/machine/VectorConstantPool.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/compiler/translation/Translator.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/object/RegisterFiles.hpp>
#include <isoline/platform/UnwindRegistration.hpp>
#include <isoline/runtime/ContextSlot.hpp>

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

    /// The bytes of a root cell a stack-map slot names: one RefWord, which execution::CompiledRoots reads as
    /// one 64-bit word (P5b D16).
    constexpr auto RootCellBytes = int64_t { sizeof(uint64_t) };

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

    /// The instruction every landing pad of one architecture starts with (P5b D15), per
    /// BranchTargetEnforcement: the word at the pad, little-endian, and the alignment of its offset.
    struct LandingPadEntryRow
    {
        Architecture architecture; ///< The architecture; equal to the row's index.
        uint32_t alignment = 1;    ///< The alignment of a pad's offset: its instructions'.
        /// The pad's first word, by the code's BranchTargetEnforcement.
        std::array<uint32_t, std::to_underlying(compiler::LastBranchTargetEnforcement) + 1> firstWord {};
    };

    /// x86-64's `endbr64` (F3 0F 1E FA), on every row: a NOP where IBT is off.
    constexpr auto Endbr64 = uint32_t { 0xfa1e0ff3 };
    /// arm64's `bti j`, where the row pads its jump targets.
    constexpr auto BtiJ = uint32_t { 0xd503249f };
    /// arm64's `ldr x27, [x29, #16]`: the context reload from the frame's context slot, where it does not.
    constexpr auto ReloadContext = uint32_t { 0xf9400bbb };

    /// Every Architecture, at its enumerator's index.
    constexpr auto LandingPadEntries = std::to_array<LandingPadEntryRow>({
        { .architecture = Architecture::X64, .alignment = 1, .firstWord = { Endbr64, Endbr64 } },
        { .architecture = Architecture::Arm64, .alignment = 4, .firstWord = { ReloadContext, BtiJ } },
    });

    static_assert(meta::firstMisplacedRow<compiler::machine::LastArchitecture>(
                      LandingPadEntries, &LandingPadEntryRow::architecture)
                      == meta::NoMisplacedRow,
                  "LandingPadEntries must hold one row per Architecture, at the index of its enumerator");

    /// Which register file an unwind record's register lies in.
    enum class RecordRegisterFile : uint8_t
    {
        None,    ///< It names no register.
        General, ///< The general registers.
        Vector,  ///< The vector registers.
    };

    /// Where a prologue record stores what it saves, from the stack pointer as its instruction leaves it.
    enum class SaveSlot : uint8_t
    {
        None,                   ///< It stores nothing.
        AtStackPointer,         ///< At the stack pointer, which it just moved (a push, a pre-index stp).
        AtStackPointerPlusSize, ///< Its size bytes above the stack pointer (a store at [sp, #size]).
    };

    /// One UnwindOperation: the register file its record names registers of, and how many, from
    /// registerNumber up (FrameDescription.hpp's descriptions); and where it stores what it saves, and how
    /// many bytes, which the frame body checks hold inside the frame (frameBodyOf()).
    struct OperationRegistersRow
    {
        UnwindOperation operation;      ///< The operation; equal to the row's index.
        RecordRegisterFile file;        ///< The file of the registers its record names.
        uint8_t registers = 0;          ///< How many it names: 0, 1, or 2 for a pair.
        SaveSlot slot = SaveSlot::None; ///< Where it stores them.
        uint8_t savedBytes = 0;         ///< The bytes it stores there.
    };

    /// Every UnwindOperation, at its enumerator's index. SaveXmm128's size is from the stack pointer at the
    /// end of the fixed allocation, which its record follows in prologue order (x86-64 Trampoline.cpp).
    constexpr auto OperationRegisters = std::to_array<OperationRegistersRow>({
        { .operation = UnwindOperation::PushNonvolatile,
          .file = RecordRegisterFile::General,
          .registers = 1,
          .slot = SaveSlot::AtStackPointer,
          .savedBytes = 8 },
        { .operation = UnwindOperation::SetFramePointer,
          .file = RecordRegisterFile::General,
          .registers = 1 },
        { .operation = UnwindOperation::AllocateSmall, .file = RecordRegisterFile::None },
        { .operation = UnwindOperation::AllocateLarge, .file = RecordRegisterFile::None },
        { .operation = UnwindOperation::SaveXmm128,
          .file = RecordRegisterFile::Vector,
          .registers = 1,
          .slot = SaveSlot::AtStackPointerPlusSize,
          .savedBytes = 16 },
        { .operation = UnwindOperation::SaveFramePointerPair,
          .file = RecordRegisterFile::None,
          .slot = SaveSlot::AtStackPointer,
          .savedBytes = 16 },
        { .operation = UnwindOperation::SaveRegisterPair,
          .file = RecordRegisterFile::General,
          .registers = 2,
          .slot = SaveSlot::AtStackPointerPlusSize,
          .savedBytes = 16 },
        { .operation = UnwindOperation::SaveFloatPair,
          .file = RecordRegisterFile::Vector,
          .registers = 2,
          .slot = SaveSlot::AtStackPointerPlusSize,
          .savedBytes = 16 },
        { .operation = UnwindOperation::AllocateStack, .file = RecordRegisterFile::None },
        { .operation = UnwindOperation::SignReturnAddress, .file = RecordRegisterFile::None },
        { .operation = UnwindOperation::SaveRegister,
          .file = RecordRegisterFile::General,
          .registers = 1,
          .slot = SaveSlot::AtStackPointerPlusSize,
          .savedBytes = 8 },
        { .operation = UnwindOperation::SaveFloat,
          .file = RecordRegisterFile::Vector,
          .registers = 1,
          .slot = SaveSlot::AtStackPointerPlusSize,
          .savedBytes = 8 },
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
                                    return compiler::hostScratchCellsOf(module.funcType(entry.typeIndex));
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

    /// The call targets: the trampoline's entry, then each typed entry once, ascending, each on
    /// CallTargetAlignment, as sealing the code requires (execution::sealRequestOf(),
    /// PlatformCodeMemory::seal()), after zeros, where UBSan's function check reads a sanitized caller's
    /// signature (compiler::EntryPrefixBytes).
    [[nodiscard]] Checked checkCallTargets(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const expected = compiler::hostCallTargetsOf(code.trampolineOffset, code.typedEntryOffsets);
        if (code.callTargets != expected || !std::ranges::all_of(expected, [&](uint32_t target) {
                return target % compiler::CallTargetAlignment == 0
                       && compiler::hasZeroEntryPrefix(code.code, target);
            }))
            return std::unexpected { PayloadError::CallTargetNotAnEntry };
        return {};
    }

    /// The frames a function of @p body may open past its own: one for the slow path of its FunctionEntry
    /// poll, and two per tail call it holds (P5b Decision D7), the range from its restored frame to its
    /// branch and the function's own range resumed after it (arm64), or the link-only range of its resizing
    /// shuffles (x86-64, one in all).
    /// @param body The function's body.
    /// @return The most frames past its own it may open.
    [[nodiscard]] uint64_t extraFramesOf(binary::Function const& body) noexcept
    {
        auto const tailCalls = std::ranges::count_if(body.body, [](binary::Instruction const& instruction) {
            auto const row = compiler::translation::callFormOf(instruction.opcode);
            return row.has_value() && row->ending == compiler::translation::CallEnding::Tail;
        });
        return 1 + (2 * static_cast<uint64_t>(tailCalls));
    }

    /// Whether @p subject's backend gives every function tail entries (machine::TailEntries): one more frame
    /// past its own per machine::TailEntryKind, last, each running at its entry's state and so signing as its
    /// entry does.
    [[nodiscard]] bool hasTailEntries(StructureSubject const& subject) noexcept
    {
        return compiler::machine::targetRowFor(subject.target.architecture).tailEntries
               == compiler::machine::TailEntries::EveryFunction;
    }

    /// Per function, where the backend gives its functions tail entries (hasTailEntries()), its Dispatched
    /// tail entry: past its entry and before the next function's (or the trampoline), at the start of one of
    /// the code's frames, as the compiler opens one for every tail entry. A dispatch row's tailCode is
    /// entered by an indirect branch, so no offset may point anywhere else. None for a backend without tail
    /// entries.
    [[nodiscard]] Checked checkTailCodeOffsets(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        if (!hasTailEntries(subject))
        {
            if (!code.tailCodeOffsets.empty())
                return std::unexpected { PayloadError::CountMismatch };
            return {};
        }
        if (code.tailCodeOffsets.size() != code.functionOffsets.size())
            return std::unexpected { PayloadError::CountMismatch };
        for (auto const [index, offset]: core::views::enumerate(code.tailCodeOffsets))
        {
            auto const function = static_cast<std::size_t>(index);
            auto const end = function + 1 < code.functionOffsets.size() ? code.functionOffsets[function + 1]
                                                                        : code.trampolineOffset;
            if (offset <= code.functionOffsets[function] || offset >= end)
                return std::unexpected { PayloadError::OffsetOutOfCode };
            if (!std::ranges::binary_search(code.frames, offset, {}, &FrameDescription::functionOffset))
                return std::unexpected { PayloadError::FrameMismatch };
        }
        return {};
    }

    /// Per function, its type's typed entry: one past the last adapter, at the start of one of the code's
    /// frames, the same for functions of one type index, ascending as the compiler emits them; 0 exactly
    /// where the target offers none for the type (machine::ITarget::hasTypedEntry()). The host calls it
    /// through a pointer, with its arguments where the type says, so no other function's entry may stand in
    /// its place.
    [[nodiscard]] Checked checkTypedEntryOffsets(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const& module = subject.module.module();
        if (code.typedEntryOffsets.size() != module.functions.size())
            return std::unexpected { PayloadError::CountMismatch };
        auto const created =
            compiler::machine::targetRowFor(subject.target.architecture).create(subject.target);
        if (!created)
            return std::unexpected { PayloadError::ValueMismatch };
        auto const& target = *created;
        auto byType = std::vector<std::optional<uint32_t>>(module.types.size());
        auto last = code.adapterOffsets.empty() ? code.trampolineOffset : code.adapterOffsets.back();
        for (auto const [offset, typeIndex]: std::views::zip(code.typedEntryOffsets, module.functions))
        {
            auto& entry = byType[typeIndex];
            if (!entry)
            {
                if ((offset != 0) != target->hasTypedEntry(module.funcType(typeIndex)))
                    return std::unexpected { PayloadError::ValueMismatch };
                if (offset != 0)
                {
                    if (offset <= last)
                        return std::unexpected { PayloadError::NotAscending };
                    if (!std::ranges::binary_search(
                            code.frames, offset, {}, &FrameDescription::functionOffset))
                        return std::unexpected { PayloadError::FrameMismatch };
                    last = offset;
                }
                entry = offset;
            }
            if (*entry != offset)
                return std::unexpected { PayloadError::ValueMismatch };
        }
        return {};
    }

    /// Whether every frame of @p code starts an entry or is one a function opens past its own: the compiler
    /// opens one frame per function, per adapter and for the trampoline, and past a function's own, within
    /// its range, the slow path of a FunctionEntry poll (unsigned, last) and its tail calls' ranges
    /// (extraFramesOf()), and its tail entry where the backend has them (hasTailEntries()), each signed as
    /// the target's ABI allows (checkFrame()). No adapter and not the trampoline has one, and none lies
    /// before the first entry. Each entry starting a frame is allStartFrames()'s to say.
    [[nodiscard]] bool onlyEntriesAndFunctionFramesStart(StructureSubject const& subject) noexcept
    {
        auto const& code = subject.code;
        auto const& bodies = subject.module.module().code;
        auto allowed = uint64_t { 0 }; // past a function's own frame, before the next entry's
        auto tailCalls = false;        // whether that function holds a tail call, whose ranges may sign
        auto const tailEntries = hasTailEntries(subject);
        // Signing frames no tail call explains seen in the function: its tail entries, which come last, so
        // that only more of them may follow one.
        auto signedTailEntries = std::size_t { 0 };
        for (auto const& frame: code.frames)
        {
            auto const function = std::ranges::lower_bound(code.functionOffsets, frame.functionOffset);
            auto const isFunction =
                function != code.functionOffsets.end() && *function == frame.functionOffset;
            // A typed entry's frame, or the pad's before it, which runs nothing. The call targets ascend and
            // are the trampoline and the typed entries (checkCallTargets()).
            if (frame.functionOffset > code.trampolineOffset
                && (std::ranges::binary_search(code.callTargets, frame.functionOffset)
                    || (std::ranges::binary_search(code.callTargets, endOf(frame)) && frame.recordCount == 0
                        && frame.signing == ReturnAddressSigning::None
                        && std::ranges::all_of(
                            std::span { code.code }.subspan(frame.functionOffset, frame.functionBytes),
                            [](std::byte byte) { return byte == std::byte { 0 }; }))))
            {
                allowed = 0;
                continue;
            }
            if (isFunction || frame.functionOffset == code.trampolineOffset
                || std::ranges::binary_search(code.adapterOffsets, frame.functionOffset)
                || std::ranges::binary_search(code.hostAdapterOffsets, frame.functionOffset))
            {
                auto const index = static_cast<std::size_t>(function - code.functionOffsets.begin());
                allowed = isFunction && index < bodies.size() ? extraFramesOf(bodies[index]) : 0;
                tailCalls = allowed > 1;
                if (isFunction && tailEntries)
                    allowed += compiler::machine::TailEntryKinds;
                signedTailEntries = 0;
                continue;
            }
            if (allowed == 0)
                return false;
            auto const signs = frame.signing != ReturnAddressSigning::None;
            // Past a tail entry's signing frame only another tail entry's follows.
            if (signedTailEntries != 0 && !signs)
                return false;
            if (!tailCalls && signs)
            {
                if (!tailEntries || ++signedTailEntries > compiler::machine::TailEntryKinds)
                    return false;
            }
            --allowed;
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
    /// and the trampoline starting one, no other but those a function opens past its own, and the trap exit
    /// inside the trampoline's.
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
        if (!allStartFrames(frames, code.functionOffsets) || !allStartFrames(frames, code.adapterOffsets)
            || !allStartFrames(frames, code.hostAdapterOffsets))
            return std::unexpected { PayloadError::FrameMismatch };
        // The typed leaf host adapters lie past the trampoline, with the typed entries
        // (docs/design/typed-host-functions.md).
        if (std::ranges::adjacent_find(code.hostAdapterOffsets, std::greater_equal {})
            != code.hostAdapterOffsets.end())
            return std::unexpected { PayloadError::NotAscending };
        if (!code.hostAdapterOffsets.empty() && code.hostAdapterOffsets.front() <= code.trampolineOffset)
            return std::unexpected { PayloadError::FrameMismatch };
        if (!onlyEntriesAndFunctionFramesStart(subject))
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
        auto const& backend = compiler::machine::targetRowFor(subject.target.architecture);
        if (site.codeOffset >= end)
            return false;
        auto const function = static_cast<std::size_t>(next - offsets.begin()) - 1;
        auto const frameBytes = compiler::machine::maximumFrameBytes(
            backend.frameRule, code.frameCosts[function], code.wideValues);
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

    /// The vector constants (P5b Decisions D11, D19): none, or 16-byte aligned, a whole number of 16-byte
    /// constants, and inside one data range, so that no byte of the pool is decoded as an instruction.
    [[nodiscard]] Checked checkConstantPool(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        constexpr auto EntryBytes = compiler::machine::VectorConstantPool::EntryBytes;
        if (code.constantPoolBytes == 0)
            return code.constantPoolOffset == 0 ? Checked {}
                                                : std::unexpected { PayloadError::PoolOutsideDataRange };
        auto const offset = uint64_t { code.constantPoolOffset };
        auto const end = offset + code.constantPoolBytes;
        auto const inside = std::ranges::any_of(code.dataRanges, [&](compiler::CodeRange const& range) {
            return range.offset <= offset && end <= uint64_t { range.offset } + range.size;
        });
        if (offset % EntryBytes != 0 || code.constantPoolBytes % EntryBytes != 0 || !inside)
            return std::unexpected { PayloadError::PoolOutsideDataRange };
        return {};
    }

    /// The values the target derives, as the compile took them from it: the landing pads its code carries,
    /// and each entry adapter's area beyond the entry overhead, which an entry checks against the native
    /// stack limit (one derivation per function type).
    [[nodiscard]] Checked checkTargetValues(StructureSubject const& subject)
    {
        constexpr auto Mismatch = std::unexpected { PayloadError::ValueMismatch };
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
                area = target.entryAdapterAreaBytes(module.funcType(typeIndex));
            if (code.adapterAreaBytes[static_cast<std::size_t>(function)] != *area)
                return Mismatch;
        }
        return {};
    }

    // ---- exception records (P5b D15, D16, D19)
    // ----------------------------------------------------------------

    /// Whether @p offset lies strictly inside @p frame: past its first byte (a return address follows its
    /// call) and before its end.
    [[nodiscard]] bool strictlyInside(FrameDescription const& frame, uint32_t offset) noexcept
    {
        return offset > frame.functionOffset && offset < endOf(frame);
    }

    /// The code index of the function whose own frame is @p frame; none where @p frame starts no function (an
    /// adapter's, the trampoline's, or an entry-poll frame).
    [[nodiscard]] std::optional<std::size_t> functionOfFrame(CompiledCode const& code,
                                                             FrameDescription const& frame) noexcept
    {
        auto const found = std::ranges::lower_bound(code.functionOffsets, frame.functionOffset);
        if (found == code.functionOffsets.end() || *found != frame.functionOffset)
            return std::nullopt;
        return static_cast<std::size_t>(found - code.functionOffsets.begin());
    }

    /// A frame of a function and that function's code index.
    struct FunctionFrame
    {
        FrameDescription const* frame = nullptr; ///< The frame.
        std::size_t function = 0;                ///< The code index of the function it belongs to.
    };

    /// The frame of a function that holds @p offset strictly inside it: the function's own frame, or a range
    /// it opens past it where its frame is built, as a tail call's resumed range (P5b Decision D7; arm64
    /// resumes the function's own range after a tail call's branch). Never an adapter's or the trampoline's.
    /// @return The frame and its function; none where no function's frame holds @p offset.
    [[nodiscard]] std::optional<FunctionFrame> functionFrameHolding(CompiledCode const& code,
                                                                    uint32_t offset) noexcept
    {
        auto const after =
            std::ranges::upper_bound(code.frames, offset, {}, &FrameDescription::functionOffset);
        if (after == code.frames.begin())
            return std::nullopt;
        auto const& frame = *std::prev(after);
        if (!strictlyInside(frame, offset) || frame.functionOffset == code.trampolineOffset
            || std::ranges::binary_search(code.adapterOffsets, frame.functionOffset))
            return std::nullopt;
        // The function whose code the frame starts in: the last function offset at or before its start.
        auto const owner = std::ranges::upper_bound(code.functionOffsets, frame.functionOffset);
        if (owner == code.functionOffsets.begin())
            return std::nullopt; // uncovered(frames-checked-before)
        return FunctionFrame { .frame = &frame,
                               .function = static_cast<std::size_t>(std::prev(owner)
                                                                    - code.functionOffsets.begin()) };
    }

    /// A range of a frame, in bytes from its frame pointer.
    struct FrameRange
    {
        int64_t begin = 0; ///< Its first byte.
        int64_t end = 0;   ///< Past its last byte.

        /// Whether both are the same range.
        [[nodiscard]] bool operator==(FrameRange const&) const noexcept = default;

        /// Whether both share a byte.
        [[nodiscard]] bool overlaps(FrameRange const& other) const noexcept
        {
            return begin < other.end && other.begin < end;
        }
    };

    /// The spill range of @p frame (compiler::FrameDescription::spillOffset, spillBytes), frame-pointer
    /// relative: where its root cells lie (P5b D16).
    [[nodiscard]] FrameRange spillRangeOf(compiler::FrameDescription const& frame) noexcept
    {
        return FrameRange { .begin = frame.spillOffset,
                            .end = int64_t { frame.spillOffset } + frame.spillBytes };
    }

    /// What a function's prologue records say of its frame, from its frame pointer: the body the unwinder
    /// resumes a landing pad in, from the stack pointer it sets (frame pointer minus
    /// compiler::frameBodyBytes()) up to the frame pointer, the frame from there to the stack pointer at its
    /// entry, and where its saves lie.
    struct FrameBody
    {
        int64_t bottom = 0;            ///< The body's stack pointer: minus frameBodyBytes().
        int64_t top = 0;               ///< The entry's stack pointer: what the frame spans above.
        std::vector<FrameRange> saves; ///< Every save's bytes, each inside [bottom, top).

        /// Whether both are the same body.
        [[nodiscard]] bool operator==(FrameBody const&) const = default;
    };

    /// The frame body of the function @p function, whose own frame is @p frame: its records replayed as
    /// compiler::frameBodyBytes() replays them, checked where that one trusts them. Exactly one record sets
    /// the frame pointer, at most as far above the stack pointer as it moved; the stack pointer moves no
    /// further than the target's frame rule lets the function's frame span (its frame cost's); and every save
    /// lies inside the frame, between the body's stack pointer and the entry's.
    /// @return The body; or FrameBodyInvalid.
    [[nodiscard]] std::expected<FrameBody, PayloadError> frameBodyOf(StructureSubject const& subject,
                                                                     FrameDescription const& frame,
                                                                     std::size_t function)
    {
        constexpr auto Invalid = std::unexpected { PayloadError::FrameBodyInvalid };
        auto const& code = subject.code;
        auto const& backend = compiler::machine::targetRowFor(subject.target.architecture);
        auto const limit = compiler::machine::maximumFrameBytes(
            backend.frameRule, code.frameCosts[function], code.wideValues);
        auto const records = std::span { code.unwindRecords }.subspan(frame.firstRecord, frame.recordCount);
        // How far the stack pointer moved below the entry's after a record; never past the limit, so the sums
        // stay far from wrapping.
        auto const movedAfter = [](uint64_t moved, compiler::UnwindRecord const& record) noexcept {
            switch (compiler::UnwindStackEffectTable[std::to_underlying(record.operation)].effect)
            {
                case compiler::StackEffect::PushesWord: return moved + 8;
                case compiler::StackEffect::MovesBySize: return moved + record.size;
                case compiler::StackEffect::None:
                case compiler::StackEffect::SetsFramePointer: break;
            }
            return moved;
        };
        auto moved = uint64_t { 0 };
        auto framePointer = std::optional<uint64_t> {}; // how far below the entry's stack pointer
        for (auto const& record: records)
        {
            moved = movedAfter(moved, record);
            if (moved > limit)
                return Invalid;
            if (compiler::UnwindStackEffectTable[std::to_underlying(record.operation)].effect
                == compiler::StackEffect::SetsFramePointer)
            {
                if (framePointer || record.size > moved)
                    return Invalid;
                framePointer = moved - record.size;
            }
        }
        if (!framePointer)
            return Invalid;
        auto body = FrameBody { .bottom = -static_cast<int64_t>(moved - *framePointer),
                                .top = static_cast<int64_t>(*framePointer),
                                .saves = {} };
        moved = 0;
        for (auto const& record: records)
        {
            moved = movedAfter(moved, record);
            auto const& row = OperationRegisters[std::to_underlying(record.operation)];
            if (row.slot == SaveSlot::None)
                continue;
            auto const stackPointer = static_cast<int64_t>(*framePointer) - static_cast<int64_t>(moved);
            auto const begin =
                stackPointer + (row.slot == SaveSlot::AtStackPointerPlusSize ? int64_t { record.size } : 0);
            auto const save = FrameRange { .begin = begin, .end = begin + row.savedBytes };
            if (save.begin < body.bottom || save.end > body.top)
                return Invalid;
            body.saves.push_back(save);
        }
        return body;
    }

    /// The frame bodies of the functions the unwinder resumes in or reads roots from: where the code has
    /// exception sites, every function's own frame (a site's landing pad resumes at its body's stack
    /// pointer), and the frame of every spill range (frameBodyOf()).
    [[nodiscard]] Checked checkFrameBodies(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        for (auto const& frame: code.frames)
        {
            auto const function = functionOfFrame(code, frame);
            if (!function || (code.exceptionSites.empty() && frame.spillBytes == 0))
                continue;
            if (auto const body = frameBodyOf(subject, frame, *function); !body)
                return std::unexpected { body.error() };
        }
        return {};
    }

    /// The spill ranges: each non-empty one on a function's own frame (the compile gives no other one:
    /// Compiler's placeSafepoints()), inside its body below the frame pointer, where the roots' cells are
    /// spill slots (P5b D16), and over none of its saves (on x86-64 the context slot among them). An empty
    /// range names no slot, whatever its offset.
    [[nodiscard]] Checked checkSpillRanges(StructureSubject const& subject)
    {
        constexpr auto Outside = std::unexpected { PayloadError::SlotOutOfFrame };
        auto const& code = subject.code;
        for (auto const& frame: code.frames)
        {
            if (frame.spillBytes == 0)
                continue;
            auto const function = functionOfFrame(code, frame);
            if (!function)
                return Outside;
            auto const body = frameBodyOf(subject, frame, *function);
            if (!body)
                return std::unexpected { body.error() }; // uncovered(frame-bodies-checked-before)
            auto const spill = spillRangeOf(frame);
            if (spill.begin < body->bottom || spill.end > 0
                || std::ranges::any_of(body->saves,
                                       [&](FrameRange const& save) { return save.overlaps(spill); }))
                return Outside;
        }
        return {};
    }

    /// The handlers and their clauses: each handler's parent an index below its own (so that every chain
    /// ends, walked iteratively), its clauses inside the clause table and its label depth past its parent's
    /// (so at least 1: its own label); each clause that catches by tag naming a tag of the module; and
    /// handlers only in code that keeps its context slot, which the unwinder matches tags through
    /// (execution::unwind()'s contextOf()).
    [[nodiscard]] Checked checkHandlers(StructureSubject const& subject)
    {
        constexpr auto OutOfRange = std::unexpected { PayloadError::IndexOutOfRange };
        auto const& code = subject.code;
        if (!code.handlers.empty() && code.contextReload != compiler::machine::ContextReload::AfterEveryCall)
            return std::unexpected { PayloadError::ValueMismatch };
        for (auto const [index, handler]: core::views::enumerate(code.handlers))
        {
            if (handler.parent != compiler::NoHandler && std::cmp_greater_equal(handler.parent, index))
                return std::unexpected { PayloadError::ParentNotBeforeIndex };
            if (uint64_t { handler.clausesBegin } + handler.clausesCount > code.catches.size())
                return OutOfRange;
            auto const enclosing = handler.parent == compiler::NoHandler
                                       ? uint32_t { 0 }
                                       : code.handlers[handler.parent].labelDepth;
            if (handler.labelDepth <= enclosing)
                return OutOfRange;
        }
        auto const& module = subject.module.module();
        auto const tags = module.importedCount(binary::ExternKind::Tag) + module.tags.size();
        for (auto const& clause: code.catches)
            if (binary::catchesByTag(clause.kind) && clause.tag >= tags)
                return OutOfRange;
        return {};
    }

    /// Where the slots of safepoints may lie, asked in the order of their offsets, so that each frame's
    /// records are replayed once: in the spill range of the function's own frame, the only one a compile
    /// records (checkSpillRanges()), for a safepoint in that frame or in a range that describes the same
    /// body, as the ranges arm64 resumes after a tail call's branch do. None for one in a range that runs
    /// without that body (a tail call's branch, the entry poll's slow path, a tail entry).
    class SlotRanges
    {
      public:
        /// @param subject What the safepoints are of; outlives this.
        explicit SlotRanges(StructureSubject const& subject) noexcept: _subject { subject } {}

        /// The range for a safepoint in @p holding, whose frame is the last one asked for or a later one.
        [[nodiscard]] FrameRange of(FunctionFrame const& holding)
        {
            if (holding.frame == _frame)
                return _range;
            _frame = holding.frame;
            auto const& code = _subject.code;
            // The function's own frame starts at its offset (checkFrames()).
            auto const own = std::ranges::lower_bound(
                code.frames, code.functionOffsets[holding.function], {}, &FrameDescription::functionOffset);
            _range = spillRangeOf(*own);
            if (_frame == &*own)
                return _range;
            if (_bodyOf != &*own)
            {
                _bodyOf = &*own;
                _body = frameBodyOf(_subject, *own, holding.function);
            }
            if (!_body || frameBodyOf(_subject, *_frame, holding.function) != _body)
                _range = {};
            return _range;
        }

      private:
        StructureSubject const& _subject;
        FrameDescription const* _frame = nullptr;        ///< The frame last asked for.
        FrameRange _range {};                            ///< Its range.
        FrameDescription const* _bodyOf = nullptr;       ///< The own frame last replayed.
        std::expected<FrameBody, PayloadError> _body {}; ///< Its body.
    };

    /// The stack maps: strictly ascending by safepoint, each safepoint strictly inside its function's own
    /// frame or a range the function opens past it, each map's slots the run after the previous map's (so
    /// that every slot is checked once, and every slot is some map's), every slot a whole word inside the
    /// spill range that holds there (SlotRanges), and its items, slots and opaque ones, no more than its
    /// function's frame cost (the stack values its root set is among), so that a sweep's count stays the
    /// reference's order.
    [[nodiscard]] Checked checkStackMaps(StructureSubject const& subject)
    {
        auto const& code = subject.code;
        auto const& maps = code.stackMaps;
        if (std::ranges::adjacent_find(maps, std::greater_equal {}, &compiler::StackMapEntry::codeOffset)
            != maps.end())
            return std::unexpected { PayloadError::NotAscending };
        auto nextSlot = uint64_t { 0 };
        auto slotRanges = SlotRanges { subject };
        for (auto const& map: maps)
        {
            if (uint64_t { map.firstSlot } + map.slotCount > code.stackMapSlots.size())
                return std::unexpected { PayloadError::IndexOutOfRange };
            if (map.firstSlot != nextSlot)
                return std::unexpected { PayloadError::CountMismatch };
            nextSlot += map.slotCount;
            auto const holding = functionFrameHolding(code, map.codeOffset);
            if (!holding)
                return std::unexpected { PayloadError::SafepointOutsideFrame };
            if (uint64_t { map.slotCount } + map.opaqueCount > code.frameCosts[holding->function])
                return std::unexpected { PayloadError::IndexOutOfRange };
            auto const spill = slotRanges.of(*holding);
            for (auto const slot: std::span { code.stackMapSlots }.subspan(map.firstSlot, map.slotCount))
                if (slot < spill.begin || int64_t { slot } + RootCellBytes > spill.end)
                    return std::unexpected { PayloadError::SlotOutsideSpillRange };
        }
        if (nextSlot != code.stackMapSlots.size())
            return std::unexpected { PayloadError::CountMismatch };
        return {};
    }

    /// Whether @p site holds what its kind's records may (compiler::SiteKindTable): a Discarded site, a
    /// native frame only (P5b D7), no label, handler, landing pad, slot or opaque item.
    [[nodiscard]] bool recordsFitKind(CompiledCode const& code, compiler::ExceptionSite const& site) noexcept
    {
        if (compiler::siteKindRow(site.kind).records == compiler::SiteRecords::Kept)
            return true;
        auto const& map = code.stackMaps[site.stackMap];
        return site.labelDepth == 0 && site.innermostHandler == compiler::NoHandler
               && site.landingPadCount == 0 && map.slotCount == 0 && map.opaqueCount == 0;
    }

    /// Whether the landing pad at @p pad starts with the instruction its target row begins every pad with,
    /// on its instruction alignment, and that instruction inside @p frame (LandingPadEntries).
    [[nodiscard]] bool startsAsALandingPad(StructureSubject const& subject,
                                           FrameDescription const& frame,
                                           uint32_t pad) noexcept
    {
        auto const& code = subject.code;
        auto const& row = LandingPadEntries[std::to_underlying(subject.target.architecture)];
        if (pad % row.alignment != 0 || uint64_t { pad } + WordBytes > endOf(frame))
            return false;
        auto const word = wordAt(code.code, pad);
        return word && *word == row.firstWord[std::to_underlying(code.branchTargets)];
    }

    /// The exception sites: strictly ascending by return address (the unwinder binary-searches them), each
    /// strictly inside its function's own frame; its innermost handler, stack map and landing pads in
    /// range, its label depth within its handler's and what its function's body can open (one label per
    /// instruction at most); its records what its kind's may hold (recordsFitKind()); its stack map at its
    /// own return address; its landing pads the run after the previous site's, one per clause along its
    /// handler chain, each inside the body of its function (past the prologue, before the frame's end), where
    /// resuming finds the frame built, and each starting as its target row starts a pad; and every landing
    /// pad some site's.
    [[nodiscard]] Checked checkExceptionSites(StructureSubject const& subject)
    {
        constexpr auto OutOfRange = std::unexpected { PayloadError::IndexOutOfRange };
        auto const& code = subject.code;
        auto const& sites = code.exceptionSites;
        auto const& bodies = subject.module.module().code;
        if (std::ranges::adjacent_find(sites, std::greater_equal {}, &compiler::ExceptionSite::returnOffset)
            != sites.end())
            return std::unexpected { PayloadError::NotAscending };
        // Each handler's clauses along its chain, itself included: parents first, as checkHandlers() ensured.
        auto chainClauses = std::vector<uint64_t>(code.handlers.size(), 0);
        for (auto const [index, handler]: core::views::enumerate(code.handlers))
            chainClauses[static_cast<std::size_t>(index)] =
                handler.clausesCount
                + (handler.parent == compiler::NoHandler ? 0 : chainClauses[handler.parent]);
        auto nextPad = uint64_t { 0 };
        for (auto const& site: sites)
        {
            if (site.codeIndex >= code.functionOffsets.size() || site.codeIndex >= bodies.size())
                return OutOfRange;
            auto const holding = functionFrameHolding(code, site.returnOffset);
            if (!holding || holding->function != site.codeIndex)
                return std::unexpected { PayloadError::SafepointOutsideFrame };
            if (site.labelDepth > bodies[site.codeIndex].body.size())
                return OutOfRange;
            auto clauses = uint64_t { 0 };
            if (site.innermostHandler != compiler::NoHandler)
            {
                if (site.innermostHandler >= code.handlers.size()
                    || code.handlers[site.innermostHandler].labelDepth > site.labelDepth)
                    return OutOfRange;
                clauses = chainClauses[site.innermostHandler];
            }
            if (site.stackMap >= code.stackMaps.size()
                || uint64_t { site.firstLandingPad } + site.landingPadCount > code.landingPads.size())
                return OutOfRange;
            if (code.stackMaps[site.stackMap].codeOffset != site.returnOffset || !recordsFitKind(code, site))
                return std::unexpected { PayloadError::ValueMismatch };
            if (site.firstLandingPad != nextPad || site.landingPadCount != clauses)
                return std::unexpected { PayloadError::CountMismatch };
            nextPad += site.landingPadCount;
            for (auto const pad:
                 std::span { code.landingPads }.subspan(site.firstLandingPad, site.landingPadCount))
            {
                // A pad lies in its function's own frame or in a range it resumes after a tail call (as its
                // site may), past that frame's prologue, where resuming finds the frame built.
                auto const padHolding = functionFrameHolding(code, pad);
                if (!padHolding || padHolding->function != site.codeIndex)
                    return std::unexpected { PayloadError::LandingPadOutsideFunction };
                auto const& padFrame = *padHolding->frame;
                if (pad < uint64_t { padFrame.functionOffset } + padFrame.prologueBytes)
                    return std::unexpected { PayloadError::LandingPadOutsideFunction };
                if (!startsAsALandingPad(subject, padFrame, pad))
                    return std::unexpected { PayloadError::LandingPadEntryMismatch };
            }
        }
        if (nextPad != code.landingPads.size())
            return std::unexpected { PayloadError::CountMismatch };
        return {};
    }

    /// The context slot imports the code relies on ascend strictly by function, and each is a function import
    /// of the module's whose type is its access's.
    [[nodiscard]] Checked checkContextSlots(StructureSubject const& subject)
    {
        auto const& imports = subject.code.contextSlots;
        if (imports.empty())
            return {};
        if (std::ranges::adjacent_find(
                imports, std::ranges::greater_equal {}, &runtime::ContextSlotImport::function)
            != imports.end())
            return std::unexpected { PayloadError::NotAscending };
        if (!compiler::translation::areContextSlotImports(
                compiler::translation::ModuleIndex { subject.module.module(),
                                                     *std::pmr::new_delete_resource() },
                imports))
            return std::unexpected { PayloadError::ValueMismatch };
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
        { .name = "tail-code-offsets", .check = &checkTailCodeOffsets },
        { .name = "fault-sites", .check = &checkFaultSites },
        { .name = "unwind-records", .check = &checkUnwindRecords },
        { .name = "unwind-table", .check = &checkUnwindTable },
        { .name = "data-ranges", .check = &checkDataRanges },
        { .name = "constant-pool", .check = &checkConstantPool },
        { .name = "target-values", .check = &checkTargetValues },
        { .name = "typed-entry-offsets", .check = &checkTypedEntryOffsets },
        { .name = "frame-bodies", .check = &checkFrameBodies },
        { .name = "spill-ranges", .check = &checkSpillRanges },
        { .name = "handlers", .check = &checkHandlers },
        { .name = "stack-maps", .check = &checkStackMaps },
        { .name = "exception-sites", .check = &checkExceptionSites },
        { .name = "context-slots", .check = &checkContextSlots },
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
