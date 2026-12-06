// SPDX-License-Identifier: Apache-2.0
//
// ReservedSharedMemoryAllocator on Windows: VirtualAlloc reserves the address space (MEM_RESERVE) and commits
// it page by page (MEM_COMMIT). Throwaway once P7's IVirtualMemory lands (plan Task 7): its row replaces this
// file.
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <new>
#include <optional>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/SharedMemoryReservation.hpp>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace isoline::runtime
{

namespace
{
    /// The host's page size: what a commit is rounded up to.
    [[nodiscard]] uint64_t hostPageBytes() noexcept
    {
        auto info = SYSTEM_INFO {};
        GetSystemInfo(&info);
        return info.dwPageSize;
    }

    /// @p bytes rounded up to whole host pages of @p pageBytes, at least one; nullopt past a size_t.
    [[nodiscard]] std::optional<std::size_t> wholePages(uint64_t bytes, uint64_t pageBytes) noexcept
    {
        auto const pages = bytes == 0 ? 1 : ((bytes - 1) / pageBytes) + 1;
        if (pages > std::numeric_limits<std::size_t>::max() / pageBytes)
            return std::nullopt;
        return static_cast<std::size_t>(pages * pageBytes);
    }

    /// A MEM_RESERVE reservation, committed from its start with MEM_COMMIT.
    class WindowsReservation final: public ISharedMemoryReservation
    {
      public:
        WindowsReservation(std::byte* base, std::size_t reserved, uint64_t pageBytes) noexcept:
            _base { base }, _reserved { reserved }, _pageBytes { pageBytes }
        {
        }

        WindowsReservation(WindowsReservation const&) = delete;
        WindowsReservation(WindowsReservation&&) = delete;
        WindowsReservation& operator=(WindowsReservation const&) = delete;
        WindowsReservation& operator=(WindowsReservation&&) = delete;

        ~WindowsReservation() override { VirtualFree(_base, 0, MEM_RELEASE); }

        [[nodiscard]] std::byte* base() const noexcept override { return _base; }

        [[nodiscard]] uint64_t reservedBytes() const noexcept override { return _reserved; }

        [[nodiscard]] std::expected<void, Refusal> commit(uint64_t bytes) noexcept override
        {
            ISOLINE_PRECONDITION(bytes <= _reserved);
            auto const target = bytes == 0 ? std::size_t { 0 } : *wholePages(bytes, _pageBytes);
            if (target <= _committed)
                return {};
            if (VirtualAlloc(_base + _committed, target - _committed, MEM_COMMIT, PAGE_READWRITE) == nullptr)
                return std::unexpected { Refusal::HostMemory };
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
    auto status = MEMORYSTATUSEX {};
    status.dwLength = sizeof(status);
    return reservableBytesUnder(GlobalMemoryStatusEx(&status) != 0
                                    ? std::optional { uint64_t { status.ullAvailVirtual } }
                                    : std::nullopt);
}

std::expected<std::unique_ptr<ISharedMemoryReservation>, Refusal> ReservedSharedMemoryAllocator::reserve(
    uint64_t bytes) noexcept
{
    auto const pageBytes = hostPageBytes();
    auto const reserved = wholePages(bytes, pageBytes);
    if (!reserved)
        return std::unexpected { Refusal::HostMemory };
    auto* const base = VirtualAlloc(nullptr, *reserved, MEM_RESERVE, PAGE_NOACCESS);
    if (base == nullptr)
        return std::unexpected { Refusal::HostMemory };
    auto* const reservation =
        new (std::nothrow) WindowsReservation { static_cast<std::byte*>(base), *reserved, pageBytes };
    if (reservation == nullptr)
    {
        VirtualFree(base, 0, MEM_RELEASE);
        return std::unexpected { Refusal::HostMemory };
    }
    return std::unique_ptr<ISharedMemoryReservation> { reservation };
}

ISharedMemoryAllocator& reservedSharedMemoryAllocator() noexcept
{
    static auto allocator = ReservedSharedMemoryAllocator {};
    return allocator;
}

} // namespace isoline::runtime
