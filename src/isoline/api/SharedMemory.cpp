// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/SharedMemory.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/AtomicAccess.hpp>

namespace isoline::api
{

namespace
{
    /// The width of memory.atomic.notify's address, which it is aligned to.
    constexpr auto NotifyWidth = uint64_t { 4 };

    /// What is wrong with a shared memory of @p type for @p engine, if anything.
    [[nodiscard]] std::expected<void, InvalidSharedMemory> checkShared(Engine const& engine,
                                                                       MemoryType const& type) noexcept
    {
        if (!engine.config().features.has(Feature::Threads))
            return std::unexpected { InvalidSharedMemory::ThreadsDisabled };
        if (type.sharing != binary::Sharing::Shared)
            return std::unexpected { InvalidSharedMemory::Unshared };
        if (!type.limits.max.has_value())
            return std::unexpected { InvalidSharedMemory::NoMaximum };
        if (std::ranges::find(binary::ValidPageSizesLog2, type.pageSizeLog2)
            == binary::ValidPageSizesLog2.end())
            return std::unexpected { InvalidSharedMemory::PageSize };
        return {};
    }

    /// Whether the @p length bytes from @p offset lie within @p sizeBytes: a memory's size only grows, so
    /// bytes within it once stay within it.
    [[nodiscard]] constexpr bool within(uint64_t offset, uint64_t length, uint64_t sizeBytes) noexcept
    {
        return offset <= sizeBytes && length <= sizeBytes - offset;
    }

    /// Whether an atomic access of @p width bytes at @p offset may run on a memory of @p sizeBytes: aligned,
    /// then within it, in the order the guest's atomic checks them (AtomicTrapOrderTable).
    [[nodiscard]] constexpr std::expected<void, MemoryAccessError> checkAtomic(uint64_t offset,
                                                                               uint64_t width,
                                                                               uint64_t sizeBytes) noexcept
    {
        if (offset % width != 0)
            return std::unexpected { MemoryAccessError::Unaligned };
        if (!within(offset, width, sizeBytes))
            return std::unexpected { MemoryAccessError::OutOfBounds };
        return {};
    }
} // namespace

std::expected<SharedMemory, SharedMemoryError> SharedMemory::create(
    Engine const& engine, MemoryType const& type, SharedMemoryOptions const& options) noexcept
{
    return create(engine, type, options, *engine.sharedMemoryAllocator());
}

std::expected<SharedMemory, SharedMemoryError> SharedMemory::create(
    Engine const& engine,
    MemoryType const& type,
    SharedMemoryOptions const& options,
    ISharedMemoryAllocator& allocator) noexcept
{
    if (auto const checked = checkShared(engine, type); !checked)
        return std::unexpected { SharedMemoryError { checked.error() } };
    // An embedder-created memory is capped by its own options (D4), and reserved for the strategy every
    // store of the engine accesses it with.
    return runtime::SharedLinearMemory::create(
               type,
               options.maxBytes,
               runtime::sharedBoundsStrategyFor(engine.memoryRequirements(type)),
               options,
               allocator)
        .transform([](std::shared_ptr<runtime::SharedLinearMemory> memory) {
            return SharedMemory { std::move(memory) };
        })
        .transform_error([](Refusal refusal) {
            return SharedMemoryError { AllocationFailure { .kind = ExternKind::Memory, .reason = refusal } };
        });
}

SharedMemory::SharedMemory(std::shared_ptr<runtime::SharedLinearMemory> memory) noexcept:
    _memory { std::move(memory) }
{
    ISOLINE_PRECONDITION(_memory != nullptr);
}

std::expected<uint64_t, MemoryGrowthError> SharedMemory::grow(uint64_t deltaPages) noexcept
{
    return _memory->grow(deltaPages).transform_error([](Refusal refusal) {
        return MemoryGrowthError { refusal };
    });
}

std::expected<void, MemoryAccessError> SharedMemory::read(uint64_t offset,
                                                          std::span<std::byte> into) const noexcept
{
    if (into.empty())
        return {};
    if (!within(offset, into.size(), _memory->sizeBytes()))
        return std::unexpected { MemoryAccessError::OutOfBounds };
    _memory->read(offset, into);
    return {};
}

std::expected<void, MemoryAccessError> SharedMemory::write(uint64_t offset,
                                                           std::span<std::byte const> from) noexcept
{
    if (from.empty())
        return {};
    if (!within(offset, from.size(), _memory->sizeBytes()))
        return std::unexpected { MemoryAccessError::OutOfBounds };
    _memory->write(offset, from);
    return {};
}

template <SharedAtomicValue T>
std::expected<T, MemoryAccessError> SharedMemory::atomicLoad(uint64_t offset) const noexcept
{
    return checkAtomic(offset, sizeof(T), _memory->sizeBytes()).transform([&] {
        return runtime::atomicLoad<T>(_memory->base() + offset);
    });
}

template <SharedAtomicValue T>
std::expected<void, MemoryAccessError> SharedMemory::atomicStore(uint64_t offset, T value) noexcept
{
    return checkAtomic(offset, sizeof(T), _memory->sizeBytes()).transform([&] {
        runtime::atomicStore<T>(_memory->base() + offset, value);
    });
}

std::expected<uint32_t, MemoryAccessError> SharedMemory::notify(uint64_t offset, uint32_t count) noexcept
{
    return checkAtomic(offset, NotifyWidth, _memory->sizeBytes()).transform([&] {
        return _memory->waiters().notify(offset, count);
    });
}

template std::expected<uint8_t, MemoryAccessError> SharedMemory::atomicLoad<uint8_t>(uint64_t) const noexcept;
template std::expected<uint16_t, MemoryAccessError> SharedMemory::atomicLoad<uint16_t>(
    uint64_t) const noexcept;
template std::expected<uint32_t, MemoryAccessError> SharedMemory::atomicLoad<uint32_t>(
    uint64_t) const noexcept;
template std::expected<uint64_t, MemoryAccessError> SharedMemory::atomicLoad<uint64_t>(
    uint64_t) const noexcept;
template std::expected<void, MemoryAccessError> SharedMemory::atomicStore<uint8_t>(uint64_t,
                                                                                   uint8_t) noexcept;
template std::expected<void, MemoryAccessError> SharedMemory::atomicStore<uint16_t>(uint64_t,
                                                                                    uint16_t) noexcept;
template std::expected<void, MemoryAccessError> SharedMemory::atomicStore<uint32_t>(uint64_t,
                                                                                    uint32_t) noexcept;
template std::expected<void, MemoryAccessError> SharedMemory::atomicStore<uint64_t>(uint64_t,
                                                                                    uint64_t) noexcept;

std::optional<SharedMemory> callerSharedMemory(HostContext const& context, uint32_t index) noexcept
{
    auto memory = context.callerSharedLinearMemory(index);
    if (memory == nullptr)
        return std::nullopt;
    return SharedMemory { std::move(memory) };
}

} // namespace isoline::api
