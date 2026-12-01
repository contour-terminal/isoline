// SPDX-License-Identifier: Apache-2.0
//
// ReservedSharedMemoryAllocator on POSIX systems: mmap reserves the address space inaccessible, mprotect
// commits it page by page. Throwaway once P7's IVirtualMemory lands (plan Task 7): its row replaces this
// file.
#include <sys/mman.h>
#include <sys/resource.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <new>
#include <optional>

#include <unistd.h>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/SharedMemoryReservation.hpp>

namespace isoline::runtime
{

namespace
{
    /// The host's page size: what a commit is rounded up to.
    [[nodiscard]] uint64_t hostPageBytes() noexcept
    {
        return static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    }

    /// @p bytes rounded up to whole host pages of @p pageBytes, at least one; nullopt past a size_t.
    [[nodiscard]] std::optional<std::size_t> wholePages(uint64_t bytes, uint64_t pageBytes) noexcept
    {
        auto const pages = bytes == 0 ? 1 : ((bytes - 1) / pageBytes) + 1;
        if (pages > std::numeric_limits<std::size_t>::max() / pageBytes)
            return std::nullopt;
        return static_cast<std::size_t>(pages * pageBytes);
    }

    /// The flags of a reservation's mmap: private, anonymous and, where the system has the flag, unaccounted.
    /// Linux charges a private mapping against overcommit only while it is writable, so the PROT_NONE
    /// reservation is never charged, and MAP_NORESERVE leaves the pages a commit makes writable uncharged
    /// too, except under strict overcommit (vm.overcommit_memory=2), which ignores the flag and charges each
    /// commit's mprotect. FreeBSD dropped MAP_NORESERVE in 11, having never implemented it: it reserves swap
    /// only for a writable anonymous mapping, so there too the reservation costs nothing and a commit's
    /// mprotect reserves what it makes writable (refused under vm.overcommit's strict accounting).
#ifdef MAP_NORESERVE
    constexpr auto ReservationMapFlags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
#else
    constexpr auto ReservationMapFlags = MAP_PRIVATE | MAP_ANONYMOUS;
#endif

    /// An mmap reservation, committed from its start with mprotect.
    class PosixReservation final: public ISharedMemoryReservation
    {
      public:
        PosixReservation(std::byte* base, std::size_t reserved, uint64_t pageBytes) noexcept:
            _base { base }, _reserved { reserved }, _pageBytes { pageBytes }
        {
        }

        PosixReservation(PosixReservation const&) = delete;
        PosixReservation(PosixReservation&&) = delete;
        PosixReservation& operator=(PosixReservation const&) = delete;
        PosixReservation& operator=(PosixReservation&&) = delete;

        ~PosixReservation() override { munmap(_base, _reserved); }

        [[nodiscard]] std::byte* base() const noexcept override { return _base; }

        [[nodiscard]] uint64_t reservedBytes() const noexcept override { return _reserved; }

        [[nodiscard]] std::expected<void, Refusal> commit(uint64_t bytes) noexcept override
        {
            ISOLINE_PRECONDITION(bytes <= _reserved);
            // Within the reservation, itself whole pages, so the rounding fits.
            auto const target = bytes == 0 ? std::size_t { 0 } : *wholePages(bytes, _pageBytes);
            if (target <= _committed)
                return {};
            if (mprotect(_base + _committed, target - _committed, PROT_READ | PROT_WRITE) != 0)
                return std::unexpected { Refusal::HostMemory }; // uncovered(host-refusal)
            _committed = target;
            return {};
        }

      private:
        std::byte* _base;
        std::size_t _reserved;
        uint64_t _pageBytes;
        std::size_t _committed =
            0; ///< The bytes readable and writable from _base; written under the memory's lock.
    };
} // namespace

uint64_t ReservedSharedMemoryAllocator::reservableBytes() const noexcept
{
    auto limit = rlimit {};
    auto const limited = getrlimit(RLIMIT_AS, &limit) == 0 && limit.rlim_cur != RLIM_INFINITY;
    return reservableBytesUnder(limited ? std::optional { static_cast<uint64_t>(limit.rlim_cur) }
                                        : std::nullopt);
}

std::expected<std::unique_ptr<ISharedMemoryReservation>, Refusal> ReservedSharedMemoryAllocator::reserve(
    uint64_t bytes) noexcept
{
    auto const pageBytes = hostPageBytes();
    auto const reserved = wholePages(bytes, pageBytes);
    if (!reserved)
        return std::unexpected { Refusal::HostMemory };
    auto* const base = mmap(nullptr, *reserved, PROT_NONE, ReservationMapFlags, -1, 0);
    if (base == MAP_FAILED)
        return std::unexpected { Refusal::HostMemory };
    auto* const reservation =
        new (std::nothrow) PosixReservation { static_cast<std::byte*>(base), *reserved, pageBytes };
    if (reservation == nullptr)
    // uncovered-begin(bad-alloc)
    {
        munmap(base, *reserved);
        return std::unexpected { Refusal::HostMemory };
    }
    // uncovered-end(bad-alloc)
    return std::unique_ptr<ISharedMemoryReservation> { reservation };
}

ISharedMemoryAllocator& reservedSharedMemoryAllocator() noexcept
{
    static auto allocator = ReservedSharedMemoryAllocator {};
    return allocator;
}

} // namespace isoline::runtime
