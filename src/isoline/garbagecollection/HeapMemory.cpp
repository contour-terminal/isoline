// SPDX-License-Identifier: Apache-2.0
#include <isoline/garbagecollection/HeapMemory.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <new>
#include <span>

namespace isoline::garbagecollection
{

IHeapMemory::~IHeapMemory() = default;

std::expected<std::span<std::byte>, AllocationFailure> HostHeapMemory::reserve(uint64_t bytes)
{
    // A span's extent is a ptrdiff_t's at most: a larger region is past what the host addresses.
    if (bytes > static_cast<uint64_t>(std::numeric_limits<std::ptrdiff_t>::max()))
        return std::unexpected { AllocationFailure { .reason = HeapRefusal::HostMemory } };
    auto* const region =
        static_cast<std::byte*>(::operator new(static_cast<std::size_t>(bytes), std::nothrow));
    if (region == nullptr)
        // uncovered-begin(host-heap-null)
        return std::unexpected { AllocationFailure { .reason = HeapRefusal::HostMemory } };
    // uncovered-end(host-heap-null)
    return std::span(region, static_cast<std::size_t>(bytes));
}

void HostHeapMemory::release(std::span<std::byte> region) noexcept
{
    ::operator delete(region.data());
}

IHeapMemory& hostHeapMemory() noexcept
{
    static auto instance = HostHeapMemory {};
    return instance;
}

} // namespace isoline::garbagecollection
