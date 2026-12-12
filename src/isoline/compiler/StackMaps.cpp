// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/compiler/StackMapBuilder.hpp>

namespace isoline::compiler
{

namespace
{
    /// One site of the module, before the sort: its return offset, and where its record is.
    struct Placed
    {
        uint32_t returnOffset = 0; ///< Its return address.
        uint32_t function = 0;     ///< Its function, by index into the input.
        uint32_t site = 0;         ///< Its record, by index into its function's sites.
    };

    /// The refusal of @p function's slots past the cap.
    [[nodiscard]] std::unexpected<CompileError> tooManySlots(uint32_t function,
                                                             uint64_t requested,
                                                             uint64_t limit) noexcept
    {
        return std::unexpected { CompileError { .code = CompileErrorCode::TooManyStackMapSlots,
                                                .function = function,
                                                .requested = requested,
                                                .limit = limit } };
    }
} // namespace

std::expected<ExceptionTables, CompileError> buildExceptionTables(std::span<FunctionSites const> functions,
                                                                  CompileLimits const& limits)
{
    auto tables = ExceptionTables {};
    // Each function's handlers and clauses, rebased: a parent's index and a run's begin move by what the
    // functions before it hold.
    auto handlerBases = std::vector<uint32_t>(functions.size(), 0);
    auto placed = std::vector<Placed> {};
    for (auto const [index, function]: core::views::enumerate(functions))
    {
        auto const handlerBase = static_cast<uint32_t>(tables.handlers.size());
        auto const catchBase = static_cast<uint32_t>(tables.catches.size());
        handlerBases[static_cast<std::size_t>(index)] = handlerBase;
        for (auto const& handler: function.handlers)
        {
            Require(handler.parent == NoHandler || handler.parent < function.handlers.size());
            tables.handlers.push_back(HandlerRecord {
                .labelDepth = handler.labelDepth,
                .parent = handler.parent == NoHandler ? NoHandler : handlerBase + handler.parent,
                .clausesBegin = catchBase + handler.clausesBegin,
                .clausesCount = handler.clausesCount });
        }
        tables.catches.insert(tables.catches.end(), function.catches.begin(), function.catches.end());
        auto slots = uint64_t { 0 };
        for (auto const [site, record]: core::views::enumerate(function.sites))
        {
            slots += record.slots.size();
            placed.push_back(Placed { .returnOffset = record.returnOffset,
                                      .function = static_cast<uint32_t>(index),
                                      .site = static_cast<uint32_t>(site) });
        }
        if (slots > limits.maxStackMapSlots)
            return tooManySlots(function.codeIndex, slots, limits.maxStackMapSlots);
    }

    // In the order of their return addresses, one map each: the maps are then sorted by codeOffset too.
    std::ranges::sort(placed, {}, &Placed::returnOffset);
    Require(std::ranges::adjacent_find(placed, {}, &Placed::returnOffset) == placed.end());
    for (auto const& entry: placed)
    {
        auto const& function = functions[entry.function];
        auto const& record = function.sites[entry.site];
        auto const isDiscarded = siteKindRow(record.kind).records == SiteRecords::Empty;
        auto const slots = isDiscarded ? std::span<int32_t const> {} : record.slots;
        auto const pads = isDiscarded ? std::span<uint32_t const> {} : record.landingPads;
        auto const handler = isDiscarded || record.handler == NoHandler
                                 ? NoHandler
                                 : handlerBases[entry.function] + record.handler;
        Require(record.handler == NoHandler || record.handler < function.handlers.size());
        // One pad per clause along the site's handler chain, which the unwinder tries in that order.
        auto clauses = std::size_t { 0 };
        for (auto link = isDiscarded ? NoHandler : record.handler; link != NoHandler;
             link = function.handlers[link].parent)
        {
            Require(link < function.handlers.size());
            clauses += function.handlers[link].clausesCount;
        }
        Require(pads.size() == clauses);
        tables.exceptionSites.push_back(
            ExceptionSite { .returnOffset = record.returnOffset,
                            .codeIndex = function.codeIndex,
                            .labelDepth = isDiscarded ? 0 : record.labelDepth,
                            .innermostHandler = handler,
                            .firstLandingPad = static_cast<uint32_t>(tables.landingPads.size()),
                            .landingPadCount = static_cast<uint32_t>(pads.size()),
                            .stackMap = static_cast<uint32_t>(tables.stackMaps.size()),
                            .kind = record.kind });
        tables.landingPads.insert(tables.landingPads.end(), pads.begin(), pads.end());
        tables.stackMaps.push_back(
            StackMapEntry { .codeOffset = record.returnOffset,
                            .firstSlot = static_cast<uint32_t>(tables.stackMapSlots.size()),
                            .slotCount = static_cast<uint32_t>(slots.size()),
                            .opaqueCount = isDiscarded ? 0 : record.opaqueCount });
        tables.stackMapSlots.insert(tables.stackMapSlots.end(), slots.begin(), slots.end());
    }
    return tables;
}

ExceptionSite const* findExceptionSite(std::span<ExceptionSite const> sites, uint32_t returnOffset) noexcept
{
    auto const found = std::ranges::lower_bound(sites, returnOffset, {}, &ExceptionSite::returnOffset);
    if (found == sites.end() || found->returnOffset != returnOffset)
        return nullptr;
    return &*found;
}

void appendRootSlots(machine::MachineFunction const& function,
                     machine::MachineSafepoint const& safepoint,
                     machine::FrameLayout const& frame,
                     machine::StackRule const& rule,
                     std::vector<int32_t>& slots)
{
    if (siteKindRow(safepoint.kind).records == SiteRecords::Empty)
        return;
    auto const framePointer = framePointerOffset(frame, rule);
    for (auto const root: function.roots(safepoint))
    {
        auto const cell = function.rootCell(root);
        Require(cell != machine::NoRootCell);
        auto const slot = static_cast<int64_t>(cell) - framePointer;
        Require(slot >= std::numeric_limits<int32_t>::min() && slot <= std::numeric_limits<int32_t>::max());
        slots.push_back(static_cast<int32_t>(slot));
    }
}

} // namespace isoline::compiler
