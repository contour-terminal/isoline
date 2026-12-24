// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/Unwinder.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <expected>
#include <iterator>
#include <ranges>
#include <span>

#include <isoline/binary/Module.hpp>
#include <isoline/compiler/StackMapBuilder.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/translation/ExceptionTranslation.hpp>
#include <isoline/execution/FrameWalker.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Unwinding.hpp>

namespace isoline::execution
{

namespace
{
    /// The frame description of the function of code index @p codeIndex: the one that starts at its offset.
    [[nodiscard]] compiler::FrameDescription const& frameOf(compiler::CompiledCode const& code,
                                                            uint32_t codeIndex) noexcept
    {
        ISOLINE_INVARIANT(codeIndex < code.functionOffsets.size());
        auto const offset = code.functionOffsets[codeIndex];
        auto const found =
            std::ranges::lower_bound(code.frames, offset, {}, &compiler::FrameDescription::functionOffset);
        ISOLINE_INVARIANT(found != code.frames.end() && found->functionOffset == offset);
        return *found;
    }

    /// The code index of the function of @p code whose code holds @p offset: the last that starts at or
    /// before it (CompiledCode::functionOffsets ascend, which a loaded object is checked for).
    [[nodiscard]] uint32_t codeIndexAt(compiler::CompiledCode const& code, uint32_t offset) noexcept
    {
        auto const after = std::ranges::upper_bound(code.functionOffsets, offset);
        ISOLINE_INVARIANT(after != code.functionOffsets.begin());
        return static_cast<uint32_t>(std::distance(code.functionOffsets.begin(), after) - 1);
    }

    /// The InstanceContext a Wasm frame keeps in its context slot (compiler::contextSlot()): its own
    /// instance's, which its catch clauses name their tags in. Only code that reloads its context keeps the
    /// slot, which every module with a try_table does (P5b D6); in any other the word there is a saved
    /// register.
    [[nodiscard]] compiler::InstanceContext const& contextOf(WalkedFrame const& frame) noexcept
    {
        ISOLINE_INVARIANT(frame.code.code->contextReload == compiler::machine::ContextReload::AfterEveryCall);
        auto const slot = compiler::contextSlot(frame.code.code->config.target.architecture).frameOffset;
        auto const address =
            frame.framePointer + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(slot));
        auto word = std::uintptr_t { 0 };
        std::memcpy(&word, reinterpret_cast<void const*>(address), sizeof(word));
        ISOLINE_INVARIANT(word != 0);
        return *reinterpret_cast<compiler::InstanceContext const*>(word);
    }

    /// Hands the landing pad of a clause of @p kind the values it reads (P5b D15): @p exception's payload
    /// where the clause catches by tag, one value per cell of @p state's host-call scratch, then its exnref
    /// in the next cell where the clause hands it (compiler::translation::exceptionReferenceCell()); the
    /// cells encoded as the stubs encode values (runtime::encodeValue()). coverHostScratch() sized the
    /// scratch for every tag's payload and one cell more.
    void deliverCaught(runtime::Store const& store,
                       compiler::ExecutionState& state,
                       runtime::ExnAddr exception,
                       binary::CatchKind kind) noexcept
    {
        auto const& caught = store.exception(exception);
        auto const payload =
            binary::catchesByTag(kind) ? std::span { caught.payload } : std::span<runtime::Value const> {};
        auto const cells = payload.size() + (binary::handsReference(kind) ? 1U : 0U);
        ISOLINE_INVARIANT(cells <= state.hostScratchCapacity);
        auto const scratch = std::span { state.hostScratch, state.hostScratchCapacity };
        for (auto const [cell, value]: std::views::zip(scratch, payload))
            cell = runtime::encodeValue(value);
        if (binary::handsReference(kind))
            scratch[payload.size()] =
                runtime::encodeValue(runtime::Ref { .kind = runtime::RefKind::Exn,
                                                    .heap = { .kind = binary::AbstractHeapType::Exn },
                                                    .address = exception });
    }

    /// Where generated code resumes in @p frame, at the landing pad of offset @p landingPad: its frame
    /// pointer, the stack pointer of its body (compiler::frameBodyBytes()) and the pad's address.
    [[nodiscard]] compiler::ResumeTarget resumeIn(WalkedFrame const& frame,
                                                  compiler::ExceptionSite const& site,
                                                  uint32_t landingPad) noexcept
    {
        auto const& code = *frame.code.code;
        auto const& description = frameOf(code, site.codeIndex);
        auto const records =
            std::span { code.unwindRecords }.subspan(description.firstRecord, description.recordCount);
        // A pad of the site's own: one per clause along its handler chain, the count its table recorded.
        ISOLINE_INVARIANT(landingPad >= site.firstLandingPad
                          && landingPad - site.firstLandingPad < site.landingPadCount
                          && landingPad < code.landingPads.size());
        return compiler::ResumeTarget {
            .framePointer = frame.framePointer,
            .stackPointer =
                frame.framePointer - static_cast<std::uintptr_t>(compiler::frameBodyBytes(records)),
            .landingPad = frame.code.base + code.landingPads[landingPad],
        };
    }

    /// The stack charge of the frame of the function at @p codeIndex of @p code, which has one.
    /// @return Its cost in stack values.
    [[nodiscard]] uint64_t frameCostOf(compiler::CompiledCode const& code, uint32_t codeIndex) noexcept
    {
        ISOLINE_INVARIANT(codeIndex < code.frameCosts.size());
        return code.frameCosts[codeIndex];
    }
} // namespace

compiler::ExceptionSite const& exceptionSiteAt(compiler::CompiledCode const& code,
                                               uint32_t returnOffset) noexcept
{
    auto const* const found = compiler::findExceptionSite(code.exceptionSites, returnOffset);
    ISOLINE_INVARIANT(found != nullptr);
    return *found;
}

compiler::ExceptionSite const* exceptionSiteOf(WalkedFrame const& frame) noexcept
{
    // Code whose calls are sites records one at every call a walk stops at (a dispatched call's host path
    // included): its translation decided so for the compile's features or the module's own use of the
    // feature (compiler::translation::ExceptionSites), which the table's presence tells either way.
    auto const& code = *frame.code.code;
    if (code.exceptionSites.empty())
        return nullptr;
    return &exceptionSiteAt(code, frame.code.offsetOf(frame.returnAddress));
}

std::expected<compiler::ResumeTarget, runtime::Abrupt> unwind(runtime::Store& store,
                                                              runtime::PollGate& gate,
                                                              compiler::ExecutionState& state,
                                                              CompiledCodeIndex const& index,
                                                              runtime::ExnAddr exception) noexcept
{
    ISOLINE_PRECONDITION(store.budgetState() == runtime::BudgetState::Settled);
    auto const tag = store.exception(exception).tag;
    auto stepsLeft = gate.reload();
    auto items = runtime::UnwindItems { gate };
    // Every Unwind poll goes through the gate's countdown, written back to the store however the walk ends.
    auto const pass = [&](uint64_t count) noexcept {
        return items.pass(count, stepsLeft);
    };
    auto const trapped = [&](runtime::Trap const& trap) noexcept {
        gate.commit(stepsLeft);
        return std::unexpected { runtime::Abrupt { trap } };
    };
    auto frames = compiler::ResumeTarget {};
    // A Wasm frame that ends: its @p labels and itself counted, its depth and stack charge given back.
    auto const leave = [&](compiler::CompiledCode const& code,
                           uint32_t codeIndex,
                           uint64_t labels) noexcept -> std::expected<void, runtime::Trap> {
        if (auto const passing = pass(labels + 1); !passing)
            return passing;
        store.releaseFrame(frameCostOf(code, codeIndex));
        ++state.callDepthLeft;
        ++frames.physicalFrames;
        ++frames.logicalFrames;
        return {};
    };
    auto walker = FrameWalker { index, state };
    while (auto const frame = walker.next())
    {
        auto const& code = *frame->code.code;
        auto const* found = exceptionSiteOf(*frame);
        if (found == nullptr)
        {
            // Code compiled without exception handling has no site table (P5b D15): its frame has no handler,
            // and its labels at the call are not recorded, so only the frame itself is counted. It is a Wasm
            // frame all the same, charged by its own function's prologue, and ends.
            auto const codeIndex = codeIndexAt(code, frame->code.offsetOf(frame->returnAddress));
            if (auto const left = leave(code, codeIndex, 0); !left)
                return trapped(left.error());
            continue;
        }
        auto const& site = *found;
        if (compiler::siteKindRow(site.kind).frame == compiler::SiteFrame::Physical)
        {
            // A native frame only (a host tail call's out-of-line call): popped, nothing of it counted.
            ++frames.physicalFrames;
            continue;
        }
        // Its labels from the site out, the try_tables among them through their parent links, and each one's
        // clauses until one catches, matched through the frame's own instance; as the interpreter does.
        auto depth = site.labelDepth;
        auto handler = site.innermostHandler;
        auto landingPad = site.firstLandingPad;
        while (handler != compiler::NoHandler)
        {
            ISOLINE_INVARIANT(handler < code.handlers.size());
            auto const& record = code.handlers[handler];
            if (auto const passing = pass(uint64_t { depth } - record.labelDepth + 1); !passing)
                return trapped(passing.error());
            for (auto const& clause:
                 std::span { code.catches }.subspan(record.clausesBegin, record.clausesCount))
            {
                if (auto const passing = pass(1); !passing)
                    return trapped(passing.error());
                if (!binary::catchesByTag(clause.kind) || contextOf(*frame).tags[clause.tag] == tag)
                {
                    gate.commit(stepsLeft);
                    deliverCaught(store, state, exception, clause.kind);
                    auto resume = resumeIn(*frame, site, landingPad);
                    resume.physicalFrames = frames.physicalFrames;
                    resume.logicalFrames = frames.logicalFrames;
                    return resume;
                }
                ++landingPad;
            }
            depth = record.labelDepth - 1;
            handler = record.parent;
        }
        // The rest of its labels, then the frame, which ends.
        if (auto const left = leave(code, site.codeIndex, depth); !left)
            return trapped(left.error());
    }
    gate.commit(stepsLeft);
    return std::unexpected { runtime::Abrupt { runtime::Thrown { .exception = exception } } };
}

} // namespace isoline::execution
