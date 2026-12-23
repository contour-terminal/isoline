// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/PausedProgram.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/PausedGuestTarget.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::symbols
{

PausedProgram::PausedProgram(debug::PausedGuest& guest, std::span<ModuleSymbols const> modules):
    _guest { &guest }
{
    _parts.reserve(modules.size());
    for (auto const& each: modules)
        _parts.push_back({ .source = &each.source.get(),
                           .stack = std::make_unique<PausedGuestStack>(guest, each.module) });
}

PausedProgram::~PausedProgram() = default;

std::optional<std::size_t> PausedProgram::partOf(uint32_t physicalFrame) const
{
    if (physicalFrame >= _guest->frames().size())
        return std::nullopt;
    auto const part = std::ranges::find_if(_parts, [physicalFrame](Part const& each) {
        return each.stack->locationOf(physicalFrame).has_value();
    });
    return part == _parts.end() ? std::nullopt
                                : std::optional { static_cast<std::size_t>(part - _parts.begin()) };
}

InnermostCode PausedProgram::innermost()
{
    auto const frames = _guest->frames();
    if (frames.empty() || frames.front().kind == debug::FrameKind::Host)
        return {};
    return { .where = frames.front().location, .source = sourceOf(0) };
}

debug::OffsetRange PausedProgram::innermostBody()
{
    auto const frames = _guest->frames();
    auto const* const module = frames.empty() ? nullptr : _guest->moduleOf(frames.front());
    if (module == nullptr)
        return {};
    auto const map = debug::CodeMap::of(*module);
    return map.has_value() ? map->bodyOf(frames.front().location.function).value_or(debug::OffsetRange {})
                           : debug::OffsetRange {};
}

std::vector<LogicalFrame> PausedProgram::frames()
{
    auto const count = static_cast<uint32_t>(_guest->frames().size());
    auto owners = std::vector<std::optional<std::size_t>> {};
    owners.reserve(count);
    for (auto const frame: std::views::iota(uint32_t { 0 }, count))
        owners.push_back(partOf(frame));

    // Of each source its own frames, in the order of the physical ones, and those of no source.
    auto result = std::vector<LogicalFrame> {};
    for (auto const frame: std::views::iota(uint32_t { 0 }, count))
        if (!owners[frame].has_value())
            result.push_back({ .physicalFrame = frame });
    for (auto const part: std::views::iota(std::size_t { 0 }, _parts.size()))
        if (std::ranges::contains(owners, std::optional { part }))
            for (auto& frame: _parts[part].source->stack(*_parts[part].stack))
                if (frame.physicalFrame < count && owners[frame.physicalFrame] == part)
                    result.push_back(std::move(frame));
    std::ranges::stable_sort(result, {}, &LogicalFrame::physicalFrame);
    return result;
}

ISymbolSource* PausedProgram::sourceOf(uint32_t physicalFrame) const
{
    auto const part = partOf(physicalFrame);
    return part.has_value() ? _parts[*part].source : nullptr;
}

IGuest& PausedProgram::guest(uint32_t physicalFrame)
{
    auto const part = partOf(physicalFrame);
    Require(part.has_value());
    return _parts[*part].stack->guest(physicalFrame);
}

} // namespace isoline::symbols
