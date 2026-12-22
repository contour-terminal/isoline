// SPDX-License-Identifier: Apache-2.0
#include <isoline/debug/PausedGuest.hpp>

#include <cstdint>
#include <ranges>
#include <span>

#include <isoline/api/Module.hpp>
#include <isoline/debug/BreakpointTable.hpp>
#include <isoline/runtime/DebugHook.hpp>

namespace isoline::debug
{

std::span<FrameInfo const> PausedGuest::frames() const noexcept
{
    if (!_frames.empty())
        return _frames;
    for (auto const* const invocation: _invocations)
    {
        // Between two invocations is the host function that made the newer one.
        if (invocation != _invocations.front())
            _frames.push_back(FrameInfo { .kind = FrameKind::Host });
        for (auto const frame: std::views::iota(uint32_t { 0 }, invocation->frameCount()))
        {
            auto const position = invocation->position(frame);
            _frames.push_back(FrameInfo { .kind = FrameKind::Wasm,
                                          .instance = position.instance,
                                          .location = _table->locationOf(position) });
        }
    }
    return _frames;
}

api::Module const* PausedGuest::moduleOf(FrameInfo const& frame) const noexcept
{
    return frame.kind == FrameKind::Host ? nullptr : _table->moduleOf(frame.instance);
}

} // namespace isoline::debug
