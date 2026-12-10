// SPDX-License-Identifier: Apache-2.0
#pragma once
// What the fiber tests run their fibers on: stacks from the system, with a shadow stack wherever this process
// runs on one, and the backends that run fibers in this build. Test support, linked into no shipped binary.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberBackendChoice.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/VirtualMemory.hpp>

namespace isoline::fiber::testing
{

/// The backends compiled into this build that run fibers: every one but None.
/// @return Them, the host's first; empty where the build has none.
[[nodiscard]] inline std::vector<FiberBackend> runningFiberBackends()
{
    auto backends = std::vector<FiberBackend> {};
    for (auto const backend: compiledFiberBackends())
        if (backend != FiberBackend::None)
            backends.push_back(backend);
    return backends;
}

/// Skips the calling case where the build has no backend that runs fibers.
inline void requireFiberBackends()
{
    if (runningFiberBackends().empty())
        SKIP("this build has no fiber backend (cmake/IsolineFiberBackend.cmake)");
}

/// Stacks from the system: SystemFiberStackAllocator over SystemVirtualMemory, with shadow stacks where this
/// process runs on them.
class SystemFiberStacks
{
  public:
    SystemFiberStacks():
        _memory {},
        _shadowStacks { platform::makeSystemShadowStackStatus()->enforcement() },
        _allocator { _memory, _shadowStacks }
    {
    }

    SystemFiberStacks(SystemFiberStacks const&) = delete;
    SystemFiberStacks(SystemFiberStacks&&) = delete;
    SystemFiberStacks& operator=(SystemFiberStacks const&) = delete;
    SystemFiberStacks& operator=(SystemFiberStacks&&) = delete;
    ~SystemFiberStacks() = default;

    /// A stack of @p usableBytes, which must be made.
    /// @param usableBytes Its usable size.
    /// @return It.
    [[nodiscard]] FiberStack stack(uint64_t usableBytes)
    {
        auto stack = _allocator.allocate(FiberStackConfig { .usableBytes = usableBytes });
        REQUIRE(stack.has_value());
        return std::move(*stack);
    }

    /// The allocator the stacks come from.
    /// @return It.
    [[nodiscard]] IFiberStackAllocator& allocator() noexcept { return _allocator; }

  private:
    platform::SystemVirtualMemory _memory;    ///< The address space.
    SystemShadowStackAllocator _shadowStacks; ///< The shadow stacks.
    SystemFiberStackAllocator _allocator;     ///< The stacks.
};

} // namespace isoline::fiber::testing
