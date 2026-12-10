// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <cstring>
#include <span>

#include <isoline/execution/FrameWalker.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::execution
{

CompiledRoots::CompiledRoots(CompiledCodeIndex const& index, compiler::ExecutionState const& state) noexcept:
    _index { &index }, _state { &state }
{
}

void CompiledRoots::appendExceptionRoots(runtime::ExceptionRoots& roots) const
{
    _values.clear();
    auto opaque = uint64_t { 0 };
    auto walker = FrameWalker { *_index, *_state };
    while (auto const frame = walker.next())
    {
        auto const& code = *frame->code.code;
        auto const& site = exceptionSiteAt(code, frame->code.offsetOf(frame->returnAddress));
        auto const& map = code.stackMaps.at(site.stackMap);
        ISOLINE_INVARIANT(map.codeOffset == site.returnOffset);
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
