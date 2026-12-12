// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include <isoline/execution/FrameWalker.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::execution
{

CompiledRoots::CompiledRoots(CompiledCodeIndex const& index,
                             compiler::ExecutionState const& state,
                             uint32_t const& invocations) noexcept:
    _index { &index }, _state { &state }, _invocations { &invocations }, _depth { invocations }
{
}

namespace
{
    /// The stack map of @p frame's site; an empty one where its code has no site table (exceptionSiteOf()):
    /// code compiled without exception handling holds no exnref, which validation refuses without the
    /// feature, so it has no root and no opaque item (P5b D15, D16).
    [[nodiscard]] compiler::StackMapEntry stackMapOf(WalkedFrame const& frame) noexcept
    {
        auto const& code = *frame.code.code;
        auto const* site = exceptionSiteOf(frame);
        if (site == nullptr)
            return compiler::StackMapEntry {};
        ISOLINE_INVARIANT(site->stackMap < code.stackMaps.size());
        auto const& map = code.stackMaps[site->stackMap];
        ISOLINE_INVARIANT(map.codeOffset == site->returnOffset);
        return map;
    }
} // namespace

void CompiledRoots::appendExceptionRoots(runtime::ExceptionRoots& roots) const
{
    // The walk starts at the exit frame of the innermost invocation, whichever it is: run for an outer one
    // while a nested one is in progress, it would read the nested one's frames for its own, counting them
    // twice and the outer's never. A sweep runs only while its stack's compiled invocations do not nest
    // (Store::addException()), so only the innermost's ever runs.
    Require(*_invocations == _depth);
    // The cells counted first, so that the values are reserved once, as the interpreter's roots are.
    auto cells = std::size_t { 0 };
    auto counter = FrameWalker { *_index, *_state };
    while (auto const frame = counter.next())
        cells += stackMapOf(*frame).slotCount;
    _values.clear();
    _values.reserve(cells);
    auto opaque = uint64_t { 0 };
    auto walker = FrameWalker { *_index, *_state };
    while (auto const frame = walker.next())
    {
        auto const& code = *frame->code.code;
        auto const map = stackMapOf(*frame);
        // Each cell a one-word RefWord at its frame-pointer-relative spill slot, decoded afresh.
        for (auto const slot: std::span { code.stackMapSlots }.subspan(map.firstSlot, map.slotCount))
        {
            auto word = uint64_t { 0 };
            auto const address =
                frame->framePointer + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(slot));
            std::memcpy(&word, reinterpret_cast<void const*>(address), sizeof(word));
            _values.emplace_back(decodeReferenceWord(word));
        }
        opaque += map.opaqueCount;
    }
    roots.ranges.emplace_back(_values);
    roots.opaqueItems += opaque;
}

} // namespace isoline::execution
