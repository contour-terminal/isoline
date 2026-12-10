// SPDX-License-Identifier: Apache-2.0
#pragma once
// What the build's sanitizer must be told of a fiber's switches: AddressSanitizer the stack it runs on next
// and the fake stack it leaves (__sanitizer_start_switch_fiber, __sanitizer_finish_switch_fiber), so that its
// no-return handling of a throw and its use-after-return checks see the right stack; ThreadSanitizer the
// fiber's own context (__tsan_create_fiber, __tsan_switch_to_fiber), so that a fiber resumed on another
// thread carries its happens-before with it. One file per sanitizer, chosen by ISOLINE_SANITIZE
// (FiberSanitizerAddress.cpp, FiberSanitizerThread.cpp); a build without one compiles none, and every hook is
// an inline no-op there (FiberSanitizerChoice.hpp), so that a switch site calls nothing but the switch (D20).
// The hooks are forced inline, so that they never are frames of their own that ThreadSanitizer records on one
// context and sees return on another.

#include <cstddef>
#include <cstdint>

#include <isoline/Inline.hpp>
#include <isoline/fiber/FiberSanitizerChoice.hpp>
#include <isoline/fiber/FiberStack.hpp>

namespace isoline::fiber
{

/// What a fiber's sanitizer hooks remember between switches.
struct FiberSanitizerContexts
{
    void* resumerFakeStack = nullptr;    ///< ASan: the resumer's fake stack, saved when it switched in.
    void* fiberFakeStack = nullptr;      ///< ASan: the fiber's fake stack, saved when it switched out.
    void const* resumerBottom = nullptr; ///< ASan: the lowest address of the resumer's stack.
    std::size_t resumerBytes = 0;        ///< ASan: the size of the resumer's stack.
    void* fiber = nullptr;               ///< TSan: the fiber's context.
    void* resumer = nullptr;             ///< TSan: the context of the thread or fiber that resumed it last.
};

/// How a fiber leaves when it switches out.
enum class FiberDeparture : uint8_t
{
    Suspends, ///< It will be switched in again: its fake stack is kept.
    Finishes, ///< It never runs again: its fake stack is freed.
};

/// One fiber's sanitizer hooks. Each call sits right next to the switch it announces, with nothing between
/// that the sanitizer tracks.
class FiberSanitizer
{
  public:
    /// TSan: creates the fiber's context.
    ISOLINE_ALWAYS_INLINE FiberSanitizer() noexcept: _contexts { initialContexts() } {}
    FiberSanitizer(FiberSanitizer const&) = delete;
    FiberSanitizer(FiberSanitizer&&) = delete;
    FiberSanitizer& operator=(FiberSanitizer const&) = delete;
    FiberSanitizer& operator=(FiberSanitizer&&) = delete;
    ~FiberSanitizer() = default;

    /// On the resumer, right before it switches into the fiber.
    /// @param fiberStack The stack the fiber runs on.
    ISOLINE_ALWAYS_INLINE void beforeSwitchIn(FiberStack const& fiberStack) noexcept
    {
        if constexpr (HostFiberSanitizerHooks == FiberSanitizerHooks::Present)
            hookBeforeSwitchIn(fiberStack);
    }

    /// On the resumer, right after the fiber switched back out.
    ISOLINE_ALWAYS_INLINE void afterSwitchIn() const noexcept
    {
        if constexpr (HostFiberSanitizerHooks == FiberSanitizerHooks::Present)
            hookAfterSwitchIn();
    }

    /// On the fiber, right after every arrival, its first included: records the resumer's stack.
    ISOLINE_ALWAYS_INLINE void afterArrival() noexcept
    {
        if constexpr (HostFiberSanitizerHooks == FiberSanitizerHooks::Present)
            hookAfterArrival();
    }

    /// On the fiber, right before it switches out.
    /// @param departure Whether it will run again.
    ISOLINE_ALWAYS_INLINE void beforeSwitchOut(FiberDeparture departure) noexcept
    {
        if constexpr (HostFiberSanitizerHooks == FiberSanitizerHooks::Present)
            hookBeforeSwitchOut(departure);
    }

    /// On the resumer, as the fiber is destroyed, never on the fiber: TSan destroys the fiber's context.
    ISOLINE_ALWAYS_INLINE void atDestruction() noexcept
    {
        if constexpr (HostFiberSanitizerHooks == FiberSanitizerHooks::Present)
            hookAtDestruction();
    }

  private:
    /// The contexts a fiber starts with: the sanitizer's, where the build has one.
    /// @return They.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE static FiberSanitizerContexts initialContexts() noexcept
    {
        if constexpr (HostFiberSanitizerHooks == FiberSanitizerHooks::Present)
            return hookedContexts();
        else
            return {};
    }

    // The sanitizer's halves of the hooks above, defined by the row's source file only: a build without a
    // sanitizer names them in discarded statements alone, which need no definition.

    /// @copydoc initialContexts
    [[nodiscard]] static FiberSanitizerContexts hookedContexts() noexcept;
    /// @copydoc beforeSwitchIn
    void hookBeforeSwitchIn(FiberStack const& fiberStack) noexcept;
    /// @copydoc afterSwitchIn
    void hookAfterSwitchIn() const noexcept;
    /// @copydoc afterArrival
    void hookAfterArrival() noexcept;
    /// @copydoc beforeSwitchOut
    void hookBeforeSwitchOut(FiberDeparture departure) noexcept;
    /// @copydoc atDestruction
    void hookAtDestruction() noexcept;

    FiberSanitizerContexts _contexts; ///< What the hooks remember.
};

} // namespace isoline::fiber
