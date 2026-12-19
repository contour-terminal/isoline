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

/// Skips the calling case where @p backend's row refuses the shadow stack this process runs on.
/// @param backend The backend the case runs its fibers on.
inline void requireRunsUnderTheShadowStack(FiberBackend backend)
{
    if (platform::makeSystemShadowStackStatus()->enforcement() == platform::ShadowStackEnforcement::Enforced
        && fiberBackendRow(backend).underShadowStack == UnderShadowStack::Refused)
        SKIP("the " << fiberBackendRow(backend).name
                    << " backend is refused while the process runs on a shadow "
                       "stack (FiberBackendTable)");
}

/// The instance of @p backend, a backend that runs fibers in this build, for a case that runs fibers on it;
/// skips the case where the backend is refused under this process's shadow stack.
/// @param backend The backend.
/// @return Its instance.
[[nodiscard]] inline IFiberBackend& runningBackend(FiberBackend backend)
{
    requireRunsUnderTheShadowStack(backend);
    return backendOf(backend);
}

/// Stacks from the system: SystemFiberStackAllocator over SystemVirtualMemory, placed as a backend needs
/// them, with shadow stacks where this process runs on them.
class SystemFiberStacks
{
  public:
    /// @param backend The backend whose fibers run on the stacks: its row's stackPlacement places them.
    explicit SystemFiberStacks(FiberBackend backend = hostFiberBackend()):
        _memory {},
        _shadowStacks { platform::makeSystemShadowStackStatus()->enforcement() },
        _allocator { _memory, _shadowStacks, fiberBackendRow(backend).stackPlacement }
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
