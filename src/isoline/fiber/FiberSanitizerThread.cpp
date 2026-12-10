// SPDX-License-Identifier: Apache-2.0
// ThreadSanitizer's hooks (sanitizer/tsan_interface.h): the fiber's own context, created with it and
// destroyed with it; before a switch in, the resumer's context (the thread's, or another fiber's), which the
// switch out returns to. A switch synchronizes the two, so a fiber resumed on another thread carries its
// happens-before.
#include <cstddef>
#include <span>
#include <utility>

#include <isoline/fiber/FiberSanitizer.hpp>
#include <sanitizer/tsan_interface.h>

namespace isoline::fiber
{

FiberSanitizer::FiberSanitizer() noexcept: _contexts { .fiber = __tsan_create_fiber(0) }
{
}

void FiberSanitizer::beforeSwitchIn(std::span<std::byte const> /*fiberStack*/) noexcept
{
    _contexts.resumer = __tsan_get_current_fiber();
    __tsan_switch_to_fiber(_contexts.fiber, 0);
}

void FiberSanitizer::afterSwitchIn() const noexcept
{
}

void FiberSanitizer::afterArrival() noexcept
{
}

void FiberSanitizer::beforeSwitchOut(FiberDeparture /*departure*/) noexcept
{
    __tsan_switch_to_fiber(std::exchange(_contexts.resumer, nullptr), 0);
}

void FiberSanitizer::atDestruction() noexcept
{
    __tsan_destroy_fiber(std::exchange(_contexts.fiber, nullptr));
}

} // namespace isoline::fiber
