// SPDX-License-Identifier: Apache-2.0
// AddressSanitizer's hooks (sanitizer/common_interface_defs.h): before a switch, the stack the switch moves
// to and where the fake stack it leaves is kept (none when it never comes back, which frees it); after it,
// the fake stack it left last time, and the bounds of the stack it came from, which the fiber's switch out
// needs.
#include <cstddef>
#include <span>

#include <isoline/fiber/FiberSanitizer.hpp>
#include <sanitizer/common_interface_defs.h>

namespace isoline::fiber
{

FiberSanitizer::FiberSanitizer() noexcept: _contexts {}
{
}

void FiberSanitizer::beforeSwitchIn(std::span<std::byte const> fiberStack) noexcept
{
    __sanitizer_start_switch_fiber(&_contexts.resumerFakeStack, fiberStack.data(), fiberStack.size());
}

void FiberSanitizer::afterSwitchIn() const noexcept
{
    __sanitizer_finish_switch_fiber(_contexts.resumerFakeStack, nullptr, nullptr);
}

void FiberSanitizer::afterArrival() noexcept
{
    __sanitizer_finish_switch_fiber(
        _contexts.fiberFakeStack, &_contexts.resumerBottom, &_contexts.resumerBytes);
}

void FiberSanitizer::beforeSwitchOut(FiberDeparture departure) noexcept
{
    __sanitizer_start_switch_fiber(departure == FiberDeparture::Suspends ? &_contexts.fiberFakeStack
                                                                         : nullptr,
                                   _contexts.resumerBottom,
                                   _contexts.resumerBytes);
}

void FiberSanitizer::atDestruction() noexcept
{
}

} // namespace isoline::fiber
