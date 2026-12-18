// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

#include <isoline/execution/FrameWalker.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::execution
{

CompiledRoots::CompiledRoots(CompiledCodeIndex const& index,
                             compiler::ExecutionState const& state,
                             runtime::NativeStackState const& stack) noexcept:
    CompiledRoots { index, state, stack, stack.entries }
{
}

CompiledRoots::CompiledRoots(CompiledCodeIndex const& index,
                             compiler::ExecutionState const& state,
                             runtime::NativeStackState const& stack,
                             uint32_t depth) noexcept:
    _index { &index }, _state { &state }, _stack { &stack }, _depth { depth }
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

    /// The exit frame the invocation at @p depth on @p stack parked; none while it is not waiting.
    [[nodiscard]] std::optional<runtime::ExitFrame> parkedExitOf(runtime::NativeStackState const& stack,
                                                                 uint32_t depth) noexcept
    {
        // The innermost first, each at a lower or equal depth than the one before it: an invocation parks at
        // most once at a time, and only the innermost on its stack runs to park.
        auto const* parked = stack.parked;
        while (parked != nullptr && parked->depth > depth)
            parked = parked->outer;
        if (parked != nullptr && parked->depth == depth)
            return parked->exit;
        return std::nullopt;
    }
} // namespace

void CompiledRoots::appendExceptionRoots(runtime::ExceptionRoots& roots) const
{
    // A waiting invocation walks from the exit frame it parked (P12 D6, #238): the execution state's is then
    // that of whichever invocation ran last, nested on this stack or on another. One not waiting is the one
    // running, the innermost on the current stack, whose exit frame the state's is: run for an outer one
    // while a nested one is in progress, the walk would read the nested one's frames for its own, counting
    // them twice and the outer's never.
    auto const parked = parkedExitOf(*_stack, _depth);
    Require(parked.has_value() || _stack->entries == _depth);
    auto const exit = parked.value_or(runtime::ExitFrame { .framePointer = _state->exitFramePointer,
                                                           .returnAddress = _state->exitReturnAddress });
    // The cells counted first, so that the values are reserved once, as the interpreter's roots are.
    auto cells = std::size_t { 0 };
    auto counter = FrameWalker { *_index, exit };
    while (auto const frame = counter.next())
        cells += stackMapOf(*frame).slotCount;
    _values.clear();
    _values.reserve(cells);
    auto opaque = uint64_t { 0 };
    auto walker = FrameWalker { *_index, exit };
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
