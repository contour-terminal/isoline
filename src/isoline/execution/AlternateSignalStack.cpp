// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/AlternateSignalStack.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <tuple>
#include <utility>

#include <isoline/meta/Check.hpp>
#include <isoline/platform/ThisPlatform.hpp>

namespace isoline::execution
{

namespace
{
    /// @p bytes rounded up to a multiple of @p unit, a power of two; nullopt where that is no u64.
    [[nodiscard]] constexpr std::optional<uint64_t> roundedUp(uint64_t bytes, uint64_t unit) noexcept
    {
        if (bytes > std::numeric_limits<uint64_t>::max() - (unit - 1))
            return std::nullopt;
        return (bytes + unit - 1) & ~(unit - 1);
    }

    /// The sizes of one stack: the stack, its guard below, and the reservation holding both.
    struct StackSizes
    {
        uint64_t stackBytes = 0;  ///< The stack, in whole pages.
        uint64_t reservation = 0; ///< Stack and guard, in whole allocation granules.
    };

    /// The sizes of a stack of at least @p bytes and @p minimumBytes in @p memory; nullopt where they are
    /// no u64.
    [[nodiscard]] std::optional<StackSizes> sizesOf(uint64_t bytes,
                                                    uint64_t minimumBytes,
                                                    platform::IVirtualMemory const& memory) noexcept
    {
        auto const pageSize = memory.pageSize();
        auto const smallest =
            minimumBytes > std::numeric_limits<uint64_t>::max() / AlternateSignalStack::MinimumMultiple
                ? std::numeric_limits<uint64_t>::max()
                : AlternateSignalStack::MinimumMultiple * minimumBytes;
        auto const stackBytes = roundedUp(std::max(bytes, smallest), pageSize);
        auto const guardBytes =
            roundedUp(std::max(platform::ThisPlatform.alternateStackGuardBytes, pageSize), pageSize);
        if (!stackBytes || !guardBytes || *stackBytes > std::numeric_limits<uint64_t>::max() - *guardBytes)
            return std::nullopt;
        auto const reservation = roundedUp(*stackBytes + *guardBytes, memory.allocationGranularity());
        if (!reservation)
            return std::nullopt;
        return StackSizes { .stackBytes = *stackBytes, .reservation = *reservation };
    }

    /// Whether @p area holds a signal frame of @p stacks' system: MinimumMultiple × its minimum.
    [[nodiscard]] bool holdsASignalFrame(platform::StackArea const& area,
                                         platform::IAlternateStack const& stacks) noexcept
    {
        return area.bytes / AlternateSignalStack::MinimumMultiple >= stacks.minimumBytes();
    }
} // namespace

std::expected<std::unique_ptr<AlternateSignalStack>, AlternateSignalStackError> AlternateSignalStack::create(
    std::shared_ptr<platform::IAlternateStack> stacks,
    std::shared_ptr<platform::IVirtualMemory> memory,
    uint64_t bytes)
{
    Require(stacks != nullptr && memory != nullptr);
    Require(std::has_single_bit(memory->pageSize()) && std::has_single_bit(memory->allocationGranularity()));
    auto const sizes = sizesOf(bytes, stacks->minimumBytes(), *memory);
    if (!sizes)
        return std::unexpected { AlternateSignalStackError::MapRefused };
    // The guard below the stack, which an overflow of it faults on rather than running into whatever lies
    // below.
    auto region = memory->reserve(sizes->reservation);
    if (!region)
        return std::unexpected { AlternateSignalStackError::MapRefused };
    auto const area = platform::StackArea { .base = region->base + (sizes->reservation - sizes->stackBytes),
                                            .bytes = sizes->stackBytes };
    auto const committed = memory->protect(platform::Region { .base = area.base, .bytes = area.bytes },
                                           platform::Protection::ReadWrite);
    if (!committed)
    {
        std::ignore = memory->release(*region);
        return std::unexpected { AlternateSignalStackError::MapRefused };
    }
    // Read before the install replaces it: what goes back once Isoline's goes.
    auto const replaced = stacks->current();
    if (!stacks->install(platform::AlternateStackSetting { .area = area, .flags = 0 }))
    {
        std::ignore = memory->release(*region);
        return std::unexpected { AlternateSignalStackError::InstallRefused };
    }
    return std::make_unique<AlternateSignalStack>(
        ConstructionKey {}, std::move(stacks), std::move(memory), *region, area, replaced);
}

AlternateSignalStack::AlternateSignalStack(ConstructionKey /*key*/,
                                           std::shared_ptr<platform::IAlternateStack> stacks,
                                           std::shared_ptr<platform::IVirtualMemory> memory,
                                           platform::Region region,
                                           platform::StackArea area,
                                           platform::AlternateStackSetting replaced) noexcept:
    _stacks { std::move(stacks) },
    _memory { std::move(memory) },
    _region { region },
    _area { area },
    _replaced { replaced },
    _owner { _stacks->currentThread() }
{
}

AlternateSignalStack::~AlternateSignalStack()
{
    ISOLINE_INVARIANT(_stacks->currentThread() == _owner);
    if (_stacks->current().area == _area)
    {
        auto const restored =
            _replaced.area != platform::StackArea {} ? _stacks->install(_replaced) : _stacks->disable();
        // The kernel still delivers signals onto it: leaked, never unmapped under it.
        if (!restored)
            return;
    }
    std::ignore = _memory->release(_region);
}

AlternateSignalStacks& AlternateSignalStacks::process()
{
    // A signature we do not own: the system's per-thread sigaltstack is process state, so is its registry.
    // Leaked, so that no exit-time destructor races a thread releasing its token.
    static auto* const stacks = new AlternateSignalStacks {};
    return *stacks;
}

std::expected<std::shared_ptr<AlternateSignalStack>, AlternateSignalStackError> AlternateSignalStacks::
    prepare(std::shared_ptr<platform::IAlternateStack> const& stacks,
            std::shared_ptr<platform::IVirtualMemory> const& memory,
            uint64_t bytes)
{
    auto const lock = std::scoped_lock { _mutex };
    std::erase_if(_live, [](LiveStack const& live) { return live.stack.expired(); });
    switch (stacks->query())
    {
        case platform::AlternateStackState::NotNeeded: return nullptr;
        case platform::AlternateStackState::Installed: {
            // Isoline's own from an earlier, live preparation of this thread is shared; another's is kept
            // when a signal frame fits it, and replaced otherwise. Only this thread's entry is locked: a
            // strong reference to another thread's stack could become its last one here, and destroy it on
            // the wrong thread.
            auto const thread = stacks->currentThread();
            auto const current = stacks->current();
            for (auto const& live: _live)
                if (live.owner == thread && live.area == current.area)
                    if (auto stack = live.stack.lock(); stack)
                        return stack;
            if (holdsASignalFrame(current.area, *stacks))
                return nullptr;
            break;
        }
        case platform::AlternateStackState::None: break;
    }
    auto created = AlternateSignalStack::create(stacks, memory, bytes);
    if (!created)
        return std::unexpected { created.error() };
    // Read through the unique_ptr create() made: GCC 14 sees a null branch in the shared_ptr's.
    auto const owner = (*created)->owner();
    auto const area = (*created)->area();
    auto shared = std::shared_ptr<AlternateSignalStack> { std::move(*created) };
    _live.push_back(LiveStack { .owner = owner, .area = area, .stack = shared });
    return shared;
}

bool isThreadPrepared(platform::IAlternateStack const& stacks) noexcept
{
    switch (stacks.query())
    {
        case platform::AlternateStackState::NotNeeded: return true;
        case platform::AlternateStackState::Installed:
            return holdsASignalFrame(stacks.current().area, stacks);
        case platform::AlternateStackState::None: break;
    }
    return false;
}

} // namespace isoline::execution
