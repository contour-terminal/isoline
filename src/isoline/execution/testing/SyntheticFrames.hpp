// SPDX-License-Identifier: Apache-2.0
#pragma once

// Synthetic compiled code and a hand-built frame-pointer chain for the unwinder, frame walker and compiled
// roots tests (P5b Task 13): CompiledCode tables written by hand, one function per frame, each stopped at one
// site, and a stack of frame records in a test buffer laid out as either target lays a frame out. No code is
// generated or executed: the code's addresses are made up, never dereferenced, and only the chain is memory.

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/FrameWalker.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace isoline::execution::testing
{

/// One catch clause of a synthetic try_table.
struct SyntheticClause
{
    binary::CatchKind kind = binary::CatchKind::CatchAll; ///< What it catches.
    uint32_t tag = 0; ///< Its tag, as its function's module indexes it; Catch and CatchRef only.
};

/// One try_table around a synthetic frame's site.
struct SyntheticTry
{
    uint32_t labelDepth = 0;                 ///< The labels open inside it, its own included.
    std::vector<SyntheticClause> clauses {}; ///< Its clauses, in order.
};

/// One function of synthetic code, stopped at its one site.
struct SyntheticFrame
{
    compiler::SiteKind kind = compiler::SiteKind::Call; ///< The site's kind.
    uint32_t labelDepth = 0;                            ///< The labels open at the site.
    std::vector<SyntheticTry> tries {};                 ///< The try_tables around it, the outermost first.
    uint64_t frameCost = 0;                             ///< The function's stack charge.
    std::vector<int32_t> rootSlots {};                  ///< Its stack map's root cells, fp-relative.
    uint32_t opaqueCount = 0;                           ///< Its stack map's opaque count.
};

/// Each synthetic function's bytes, the trampoline's and each adapter's.
inline constexpr auto SyntheticFunctionBytes = uint32_t { 0x100 };
inline constexpr auto SyntheticTrampolineBytes = uint32_t { 0x40 };
inline constexpr auto SyntheticAdapterBytes = uint32_t { 0x20 };

/// Where a synthetic function's site returns to, from the function's start.
inline constexpr auto SyntheticSiteOffset = uint32_t { 0x10 };

/// Where each landing pad of a synthetic function lies, from its start: one per clause after the first.
inline constexpr auto SyntheticFirstPadOffset = uint32_t { 0x80 };
inline constexpr auto SyntheticPadStride = uint32_t { 0x8 };

/// The body bytes of every synthetic frame (compiler::frameBodyBytes() of its records).
inline constexpr auto SyntheticBodyBytes = uint32_t { 48 };

/// The offset of function @p codeIndex's site's return address.
[[nodiscard]] constexpr uint32_t syntheticSiteOffset(uint32_t codeIndex) noexcept
{
    return static_cast<uint32_t>(compiler::LeadingPadBytes) + (codeIndex * SyntheticFunctionBytes)
           + SyntheticSiteOffset;
}

/// The bytes of the callee-saved registers a synthetic x86-64 frame pushes below its frame pointer: rbx's
/// and r12's, part of its body.
inline constexpr auto SyntheticX64PushedBytes = uint32_t { 16 };

/// The prologue records of a synthetic frame on @p architecture: the frame link built, the frame pointer set,
/// SyntheticBodyBytes allocated; the frame of @p function. On x86-64, as a lowered frame with saved
/// registers, rbx and r12 pushed below the frame pointer and only the rest allocated: the pushes are body
/// bytes too.
[[nodiscard]] inline std::vector<compiler::UnwindRecord> syntheticPrologue(
    compiler::machine::Architecture architecture, uint32_t function)
{
    using compiler::UnwindOperation;
    if (architecture == compiler::machine::Architecture::X64)
        return {
            { .function = function, .prologueOffset = 1, .operation = UnwindOperation::PushNonvolatile },
            { .function = function, .prologueOffset = 4, .operation = UnwindOperation::SetFramePointer },
            { .function = function,
              .prologueOffset = 5,
              .operation = UnwindOperation::PushNonvolatile,
              .registerNumber = 3 }, // push rbx
            { .function = function,
              .prologueOffset = 7,
              .operation = UnwindOperation::PushNonvolatile,
              .registerNumber = 12 }, // push r12
            { .function = function,
              .prologueOffset = 11,
              .operation = UnwindOperation::AllocateSmall,
              .size = SyntheticBodyBytes - SyntheticX64PushedBytes },
        };
    return {
        { .function = function,
          .prologueOffset = 4,
          .operation = UnwindOperation::SaveFramePointerPair,
          .registerNumber = 29,
          .size = 64 },
        { .function = function,
          .prologueOffset = 8,
          .operation = UnwindOperation::SetFramePointer,
          .registerNumber = 29 },
        { .function = function,
          .prologueOffset = 12,
          .operation = UnwindOperation::AllocateStack,
          .size = SyntheticBodyBytes },
    };
}

/// Synthetic code for @p architecture: one function per frame of @p frames, each with its one site, its
/// try_tables, clauses, landing pads and stack map; then the trampoline and one adapter per function. It is
/// code compiled with exception handling, as only such code has site tables; and code that keeps its context
/// in its frames' context slots where any frame has a try_table, as the translation decides
/// (compiler::translation::contextReloadOf()).
[[nodiscard]] inline compiler::CompiledCode syntheticCode(compiler::machine::Architecture architecture,
                                                          std::span<SyntheticFrame const> frames)
{
    // Every member without a default spelt, the tables filled below.
    auto code = compiler::CompiledCode {
        .config =
            compiler::CompileConfig { compiler::machine::TargetDescription { .architecture = architecture },
                                      runtime::ExecutionMode::Deterministic },
        .code = {},
        .functionOffsets = {},
        .adapterOffsets = {},
        .frameCosts = {},
        .tailCodeOffsets = {},
        .typedEntryOffsets = {},
        .hostAdapterOffsets = {},
        .hostScratchValues = {},
        .adapterAreaBytes = {},
        .dataRanges = {},
        .faultSites = {},
        .frames = {},
        .unwindRecords = {},
        .callTargets = {},
    };
    auto const count = static_cast<uint32_t>(frames.size());
    code.trampolineOffset =
        static_cast<uint32_t>(compiler::LeadingPadBytes) + (count * SyntheticFunctionBytes);
    code.trapExitOffset = code.trampolineOffset + 8;
    for (auto const index: std::views::iota(uint32_t { 0 }, count))
    {
        auto const& frame = frames[index];
        auto const functionOffset =
            static_cast<uint32_t>(compiler::LeadingPadBytes) + (index * SyntheticFunctionBytes);
        code.functionOffsets.push_back(functionOffset);
        code.adapterOffsets.push_back(code.trampolineOffset + SyntheticTrampolineBytes
                                      + (index * SyntheticAdapterBytes));
        code.frameCosts.push_back(frame.frameCost);
        auto records = syntheticPrologue(architecture, static_cast<uint32_t>(code.frames.size()));
        code.frames.push_back(compiler::FrameDescription {
            .functionOffset = functionOffset,
            .functionBytes = SyntheticFunctionBytes,
            .prologueBytes = records.back().prologueOffset,
            .firstRecord = static_cast<uint32_t>(code.unwindRecords.size()),
            .recordCount = static_cast<uint32_t>(records.size()),
        });
        code.unwindRecords.insert(code.unwindRecords.end(), records.begin(), records.end());
        // The try_tables, the outermost first, each the parent of the next.
        auto innermost = compiler::NoHandler;
        for (auto const& tried: frame.tries)
        {
            code.handlers.push_back(
                compiler::HandlerRecord { .labelDepth = tried.labelDepth,
                                          .parent = innermost,
                                          .clausesBegin = static_cast<uint32_t>(code.catches.size()),
                                          .clausesCount = static_cast<uint32_t>(tried.clauses.size()) });
            innermost = static_cast<uint32_t>(code.handlers.size() - 1);
            for (auto const& clause: tried.clauses)
                code.catches.push_back(compiler::CatchRecord { .kind = clause.kind, .tag = clause.tag });
        }
        // The site's landing pads: its try_tables' clauses, the innermost's first.
        auto const firstPad = static_cast<uint32_t>(code.landingPads.size());
        auto pad = functionOffset + SyntheticFirstPadOffset;
        for (auto const& tried: std::views::reverse(frame.tries))
        {
            for ([[maybe_unused]] auto const& clause: tried.clauses)
            {
                code.landingPads.push_back(pad);
                pad += SyntheticPadStride;
            }
        }
        auto const returnOffset = syntheticSiteOffset(index);
        code.stackMaps.push_back(
            compiler::StackMapEntry { .codeOffset = returnOffset,
                                      .firstSlot = static_cast<uint32_t>(code.stackMapSlots.size()),
                                      .slotCount = static_cast<uint32_t>(frame.rootSlots.size()),
                                      .opaqueCount = frame.opaqueCount });
        code.stackMapSlots.insert(code.stackMapSlots.end(), frame.rootSlots.begin(), frame.rootSlots.end());
        code.exceptionSites.push_back(compiler::ExceptionSite {
            .returnOffset = returnOffset,
            .codeIndex = index,
            .labelDepth = frame.labelDepth,
            .innermostHandler = innermost,
            .firstLandingPad = firstPad,
            .landingPadCount = static_cast<uint32_t>(code.landingPads.size()) - firstPad,
            .stackMap = static_cast<uint32_t>(code.stackMaps.size() - 1),
            .kind = frame.kind });
    }
    code.codeBytes = code.trampolineOffset + SyntheticTrampolineBytes + (count * SyntheticAdapterBytes);
    code.config.features = code.config.features.with(Feature::ExceptionHandling);
    if (!code.handlers.empty())
        code.contextReload = compiler::machine::ContextReload::AfterEveryCall;
    return code;
}

/// @p code as code compiled without exception handling has it (P5b D15, frames without sites): no site
/// table, so no handler, clause, landing pad or stack map either, and no context slot.
[[nodiscard]] inline compiler::CompiledCode withoutExceptionHandling(compiler::CompiledCode code)
{
    code.config.features = code.config.features.without(Feature::ExceptionHandling);
    code.exceptionSites.clear();
    code.handlers.clear();
    code.catches.clear();
    code.landingPads.clear();
    code.stackMaps.clear();
    code.stackMapSlots.clear();
    code.contextReload = compiler::machine::ContextReload::None;
    return code;
}

/// The landing pad offset of function @p codeIndex's clause @p ordinal, counted as its site tries them.
[[nodiscard]] constexpr uint32_t syntheticPadOffset(uint32_t codeIndex, uint32_t ordinal) noexcept
{
    return static_cast<uint32_t>(compiler::LeadingPadBytes) + (codeIndex * SyntheticFunctionBytes)
           + SyntheticFirstPadOffset + (ordinal * SyntheticPadStride);
}

/// An offset inside adapter @p codeIndex of @p code: where its call into the function returns.
[[nodiscard]] inline uint32_t syntheticAdapterReturnOffset(compiler::CompiledCode const& code,
                                                           uint32_t codeIndex = 0)
{
    return code.adapterOffsets.at(codeIndex) + 4;
}

/// A hand-built stack of frame records in a test buffer, laid out as @p architecture lays a frame out: the
/// caller's frame pointer at [fp], the return address at [fp + 8], the context slot at its ContextSlotTable
/// offset. Frame 0 is the newest, at the lowest address; each frame takes FrameWords words.
class FrameChain
{
  public:
    /// The words each frame takes, its frame pointer at its middle.
    static constexpr auto FrameWords = std::size_t { 16 };

    /// A chain of @p frames frames, every word 0.
    FrameChain(compiler::machine::Architecture architecture, std::size_t frames):
        _architecture { architecture }, _words(frames * FrameWords, 0)
    {
    }

    /// The frame pointer of frame @p frame.
    [[nodiscard]] std::uintptr_t framePointer(std::size_t frame) const
    {
        Require(frame * FrameWords < _words.size());
        return reinterpret_cast<std::uintptr_t>(&_words.at((frame * FrameWords) + (FrameWords / 2)));
    }

    /// Writes frame @p frame's record: its caller's frame pointer and the return address into its caller.
    void link(std::size_t frame, std::uintptr_t callerFramePointer, std::uintptr_t returnAddress)
    {
        store(framePointer(frame) + CallerFramePointerOffset, callerFramePointer);
        store(framePointer(frame) + ReturnAddressOffset, returnAddress);
    }

    /// Writes frame @p frame's context slot.
    void setContext(std::size_t frame, compiler::InstanceContext const* context)
    {
        auto const offset = compiler::contextSlot(_architecture).frameOffset;
        store(framePointer(frame) + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(offset)),
              reinterpret_cast<std::uintptr_t>(context));
    }

    /// Writes @p word at @p offset from frame @p frame's frame pointer.
    void setCell(std::size_t frame, int32_t offset, uint64_t word)
    {
        store(framePointer(frame) + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(offset)), word);
    }

  private:
    /// Writes @p word at @p address, a word of the chain.
    void store(std::uintptr_t address, uint64_t word)
    {
        auto const first = reinterpret_cast<std::uintptr_t>(_words.data());
        Require(address >= first && address < first + (_words.size() * sizeof(uint64_t))
                && (address - first) % sizeof(uint64_t) == 0);
        _words.at((address - first) / sizeof(uint64_t)) = word;
    }

    compiler::machine::Architecture _architecture;
    std::vector<uint64_t> _words;
};

} // namespace isoline::execution::testing
