// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>

#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>

namespace isoline::runtime
{

/// The default shared memory allocator: address space reserved inaccessible in an IVirtualMemory and
/// committed in whole pages from its start as a memory grows (Protection::ReadWrite), zeroed by the system.
/// Every reservation keeps the virtual memory alive, as a shared memory may outlive whoever made it.
class ReservedSharedMemoryAllocator final: public ISharedMemoryAllocator
{
  public:
    /// @param virtualMemory Where its memories are reserved (checked: not null).
    explicit ReservedSharedMemoryAllocator(std::shared_ptr<platform::IVirtualMemory> virtualMemory) noexcept;

    /// @copydoc ISharedMemoryAllocator::reservableBytes
    /// The virtual memory's (IVirtualMemory::reservableBytes()).
    [[nodiscard]] uint64_t reservableBytes() const noexcept override;

    /// @copydoc ISharedMemoryAllocator::reserve
    /// The reservation is @p bytes rounded up to the allocation granularity, at least one granule.
    [[nodiscard]] std::expected<std::unique_ptr<ISharedMemoryReservation>, Refusal> reserve(
        uint64_t bytes) noexcept override;

  private:
    std::shared_ptr<platform::IVirtualMemory> _virtualMemory; ///< Where memories are reserved.
};

/// The process's ReservedSharedMemoryAllocator, over the system's virtual memory: what a runtime::Store
/// reserves its shared memories through unless its StoreServices name another (api::Engine names its own,
/// over EngineConfig::virtualMemory). It holds no state but the virtual memory, so sharing it couples
/// nothing.
/// @return The allocator.
[[nodiscard]] ISharedMemoryAllocator& reservedSharedMemoryAllocator() noexcept;

} // namespace isoline::runtime
