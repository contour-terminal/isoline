// SPDX-License-Identifier: Apache-2.0
// ThreadSanitizer's hooks (sanitizer/tsan_interface.h): the fiber's own context, created with it and
// destroyed with it; before a switch in, the resumer's context (the thread's, or another fiber's), which the
// switch out returns to. A switch synchronizes the two, so a fiber resumed on another thread carries its
// happens-before.
#include <utility>

#include <isoline/fiber/FiberSanitizer.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <sanitizer/tsan_interface.h>

// The hooks are not instrumented themselves: one that switches ThreadSanitizer's fiber context would
// otherwise record its own return on the other context's call stack, which never saw its call.
#if __has_cpp_attribute(clang::disable_sanitizer_instrumentation)
    #define ISOLINE_FIBER_UNINSTRUMENTED [[clang::disable_sanitizer_instrumentation]]
#else
    #define ISOLINE_FIBER_UNINSTRUMENTED [[gnu::no_sanitize_thread]]
#endif

namespace isoline::fiber
{

ISOLINE_FIBER_UNINSTRUMENTED FiberSanitizerContexts FiberSanitizer::hookedContexts() noexcept
{
    return { .fiber = __tsan_create_fiber(0) };
}

ISOLINE_FIBER_UNINSTRUMENTED void FiberSanitizer::hookBeforeSwitchIn(
    FiberStack const& /*fiberStack*/) noexcept
{
    _contexts.resumer = __tsan_get_current_fiber();
    __tsan_switch_to_fiber(_contexts.fiber, 0);
}

ISOLINE_FIBER_UNINSTRUMENTED void FiberSanitizer::hookAfterSwitchIn() const noexcept
{
}

ISOLINE_FIBER_UNINSTRUMENTED void FiberSanitizer::hookAfterArrival() noexcept
{
}

ISOLINE_FIBER_UNINSTRUMENTED void FiberSanitizer::hookBeforeSwitchOut(FiberDeparture /*departure*/) noexcept
{
    __tsan_switch_to_fiber(std::exchange(_contexts.resumer, nullptr), 0);
}

ISOLINE_FIBER_UNINSTRUMENTED void FiberSanitizer::hookAtDestruction() noexcept
{
    __tsan_destroy_fiber(std::exchange(_contexts.fiber, nullptr));
}

} // namespace isoline::fiber
