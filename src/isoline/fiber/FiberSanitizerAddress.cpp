// SPDX-License-Identifier: Apache-2.0
// AddressSanitizer's hooks (sanitizer/common_interface_defs.h): before a switch, the stack the switch moves
// to and where the fake stack it leaves is kept (none when it never comes back, which frees it); after it,
// the fake stack it left last time, and the bounds of the stack it came from, which the fiber's switch out
// needs.
#include <cstddef>
#include <span>

#include <isoline/fiber/FiberSanitizer.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <sanitizer/common_interface_defs.h>

namespace isoline::fiber
{

FiberSanitizerContexts FiberSanitizer::hookedContexts() noexcept
{
    return {};
}

void FiberSanitizer::hookBeforeSwitchIn(FiberStack const& fiberStack) noexcept
{
    // An OS-placed stack's bounds are the OS's: AddressSanitizer is told none.
    auto const stack = fiberStack.placement() == StackPlacement::Isoline
                           ? std::span<std::byte const> { fiberStack.usable() }
                           : std::span<std::byte const> {};
    __sanitizer_start_switch_fiber(&_contexts.resumerFakeStack, stack.data(), stack.size());
}

void FiberSanitizer::hookAfterSwitchIn() const noexcept
{
    __sanitizer_finish_switch_fiber(_contexts.resumerFakeStack, nullptr, nullptr);
}

void FiberSanitizer::hookAfterArrival() noexcept
{
    __sanitizer_finish_switch_fiber(
        _contexts.fiberFakeStack, &_contexts.resumerBottom, &_contexts.resumerBytes);
}

void FiberSanitizer::hookBeforeSwitchOut(FiberDeparture departure) noexcept
{
    __sanitizer_start_switch_fiber(departure == FiberDeparture::Suspends ? &_contexts.fiberFakeStack
                                                                         : nullptr,
                                   _contexts.resumerBottom,
                                   _contexts.resumerBytes);
}

void FiberSanitizer::hookAtDestruction() noexcept
{
}

} // namespace isoline::fiber
