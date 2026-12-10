// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/ReservedSharedMemoryAllocator.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <tuple>
#include <utility>

#include <isoline/meta/Check.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>

namespace isoline::runtime
{

namespace
{
    /// @p bytes rounded up to a multiple of @p unit, at least one.
    /// @param bytes The size.
    /// @param unit The multiple, not 0.
    /// @return It; or std::nullopt when it is no u64.
    [[nodiscard]] constexpr std::optional<uint64_t> wholeUnits(uint64_t bytes, uint64_t unit) noexcept
    {
        auto const units = bytes == 0 ? uint64_t { 1 } : ((bytes - 1) / unit) + 1;
        if (units > std::numeric_limits<uint64_t>::max() / unit)
            return std::nullopt;
        return units * unit;
    }

    /// A reservation of an IVirtualMemory, committed from its start and released when destroyed.
    class VirtualMemoryReservation final: public ISharedMemoryReservation
    {
      public:
        /// @param virtualMemory The address space the reservation was made in.
        /// @param region The reservation, which this owns from now on, nothing of it committed.
        VirtualMemoryReservation(std::shared_ptr<platform::IVirtualMemory> virtualMemory,
                                 platform::Region region) noexcept:
            _virtualMemory { std::move(virtualMemory) }, _region { region }
        {
        }

        VirtualMemoryReservation(VirtualMemoryReservation const&) = delete;
        VirtualMemoryReservation(VirtualMemoryReservation&&) = delete;
        VirtualMemoryReservation& operator=(VirtualMemoryReservation const&) = delete;
        VirtualMemoryReservation& operator=(VirtualMemoryReservation&&) = delete;

        /// Releases the reservation. A refused release only leaks address space, which nobody is left to be
        /// told about.
        ~VirtualMemoryReservation() override { std::ignore = _virtualMemory->release(_region); }

        [[nodiscard]] std::byte* base() const noexcept override { return _region.base; }

        [[nodiscard]] uint64_t reservedBytes() const noexcept override { return _region.bytes; }

        /// Commits the pages @p bytes span past those committed. A refused commit is undone whole, as the
        /// system may have committed part of the range before it refused: an agent's access past the length
        /// still faults rather than reaching a page committed for nothing.
        ///
        /// Where the system refuses the undo too, part of the range may stay readable and writable past the
        /// length, which the memory does not publish. The guest's grow is refused all the same, and the
        /// reservation is poisoned: it refuses every later commit without asking the system, so the memory
        /// never grows over pages whose state it cannot know. A refusal of the embedder's IVirtualMemory
        /// thus ends no process; the stray pages lie within the reservation, reached by no other memory.
        [[nodiscard]] std::expected<void, Refusal> commit(uint64_t bytes) noexcept override
        {
            ISOLINE_PRECONDITION(bytes <= _region.bytes);
            if (_health == ReservationHealth::Poisoned)
                return std::unexpected { Refusal::HostMemory };
            // Within the reservation, itself whole pages, so the rounding fits.
            auto const target = bytes == 0 ? uint64_t { 0 } : *wholeUnits(bytes, _virtualMemory->pageSize());
            if (target <= _committed)
                return {};
            auto const fresh =
                platform::Region { .base = _region.base + _committed, .bytes = target - _committed };
            if (!_virtualMemory->protect(fresh, platform::Protection::ReadWrite))
            {
                if (!_virtualMemory->protect(fresh, platform::Protection::None))
                    _health = ReservationHealth::Poisoned;
                return std::unexpected { Refusal::HostMemory };
            }
            _committed = target;
            return {};
        }

      private:
        /// Whether the pages past what is committed are known to be inaccessible.
        enum class ReservationHealth : uint8_t
        {
            Sound,    ///< They are: commits go on.
            Poisoned, ///< A refused commit could not be undone: every later commit is refused.
        };

        std::shared_ptr<platform::IVirtualMemory> _virtualMemory; ///< The address space of the reservation.
        platform::Region _region;                                 ///< The reservation, owned.
        uint64_t _committed =
            0; ///< The bytes readable and writable from its base; written under the memory's lock.
        /// Whether commits go on; written under the memory's lock.
        ReservationHealth _health = ReservationHealth::Sound;
    };
} // namespace

ReservedSharedMemoryAllocator::ReservedSharedMemoryAllocator(
    std::shared_ptr<platform::IVirtualMemory> virtualMemory) noexcept:
    _virtualMemory { std::move(virtualMemory) }
{
    ISOLINE_PRECONDITION(_virtualMemory != nullptr);
}

uint64_t ReservedSharedMemoryAllocator::reservableBytes() const noexcept
{
    return _virtualMemory->reservableBytes();
}

std::expected<std::unique_ptr<ISharedMemoryReservation>, Refusal> ReservedSharedMemoryAllocator::reserve(
    uint64_t bytes) noexcept
{
    auto const reserved = wholeUnits(bytes, _virtualMemory->allocationGranularity());
    if (!reserved)
        return std::unexpected { Refusal::HostMemory };
    auto region = _virtualMemory->reserve(*reserved);
    if (!region)
        return std::unexpected { Refusal::HostMemory };
    auto* const reservation = new (std::nothrow) VirtualMemoryReservation { _virtualMemory, *region };
    if (reservation == nullptr)
    // uncovered-begin(bad-alloc)
    {
        std::ignore = _virtualMemory->release(*region);
        return std::unexpected { Refusal::HostMemory };
    }
    // uncovered-end(bad-alloc)
    return std::unique_ptr<ISharedMemoryReservation> { reservation };
}

ISharedMemoryAllocator& reservedSharedMemoryAllocator() noexcept
{
    static auto allocator =
        ReservedSharedMemoryAllocator { std::make_shared<platform::SystemVirtualMemory>() };
    return allocator;
}

} // namespace isoline::runtime
