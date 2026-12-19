// SPDX-License-Identifier: Apache-2.0
// The switch sites of a fiber (D7) are switchIntoFiber() and switchOutOfFiber(), each never inlined
// (ISOLINE_FIBER_SWITCH_SITE, the front end's noinline attribute, fiber/CMakeLists.txt), so that nothing
// thread-affine one of their callers holds is live across the switch; scripts/check-thread-local.py holds
// them to that. Each ends in its switch, with the sanitizer hooks no-ops in a build without a sanitizer
// (FiberSanitizer.hpp), so that the switch is a tail call: no return of theirs sits above it, which would
// mispredict on every switch (a switch returns into the other stack's calls; D20).
#include <isoline/fiber/Fiber.hpp>

#include <core/Assert.hpp>

#include <cstdlib>
#include <expected>
#include <functional>
#include <memory>
#include <utility>

#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberBackendChoice.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberSanitizer.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::fiber
{

Fiber::Fiber(FiberStack stack, std::function<void(Fiber&)> entry) noexcept:
    _stack { std::move(stack) }, _entry { std::move(entry) }, _switcher {}, _sanitizer {}
{
}

std::expected<std::unique_ptr<Fiber>, FiberError> Fiber::create(FiberStack stack,
                                                                std::function<void(Fiber&)> entry)
{
    return create(backendOf(hostFiberBackend()), std::move(stack), std::move(entry));
}

std::expected<std::unique_ptr<Fiber>, FiberError> Fiber::create(IFiberBackend& backend,
                                                                FiberStack stack,
                                                                std::function<void(Fiber&)> entry)
{
    // A backend whose row refuses the shadow stack the stack carries runs no fiber on it; its prepare()
    // refuses it too, and every stack while the process runs on a shadow stack.
    if (!runsUnderItsShadowStack(backend.kind(), stack))
        return std::unexpected { FiberError::Unsupported };
    // The backend holds the fiber's address and the stack's place in it, so it is prepared once the fiber
    // exists.
    auto fiber = std::unique_ptr<Fiber> { new Fiber { std::move(stack), std::move(entry) } };
    auto switcher = backend.prepare(fiber->_stack, &Fiber::run, fiber.get());
    if (!switcher)
        return std::unexpected { switcher.error() };
    fiber->_switcher = std::move(*switcher);
    return fiber;
}

std::expected<std::unique_ptr<Fiber>, FiberError> Fiber::create(IFiberBackend& backend,
                                                                FiberStack stack,
                                                                std::function<void(Fiber&)> entry,
                                                                IFiberStackAllocator& stacks)
{
    auto fiber = std::unique_ptr<Fiber> {};
    try
    {
        fiber.reset(new Fiber { std::move(stack), std::move(entry) });
    }
    catch (...)
    {
        // The allocation failed before the stack moved into the fiber.
        stacks.release(std::move(stack));
        throw;
    }
    auto switcher = std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> {};
    try
    {
        switcher = backend.prepare(fiber->_stack, &Fiber::run, fiber.get());
    }
    catch (...)
    {
        // The backend could not allocate the switcher: the fiber never ran, and its stack goes back.
        stacks.release(retire(std::move(fiber)));
        throw;
    }
    if (!switcher)
    {
        stacks.release(retire(std::move(fiber)));
        return std::unexpected { switcher.error() };
    }
    fiber->_switcher = std::move(*switcher);
    return fiber;
}

Fiber::~Fiber()
{
    // D13: no fiber is freed with live frames; its owner unwinds it first.
    ISOLINE_PRECONDITION(hasNoLiveFrames());
    _sanitizer.atDestruction();
}

bool Fiber::hasNoLiveFrames() const noexcept
{
    return _phase == Phase::Fresh || _phase == Phase::Finished;
}

FiberStack Fiber::retire(std::unique_ptr<Fiber> fiber) noexcept
{
    ISOLINE_PRECONDITION(fiber != nullptr && fiber->hasNoLiveFrames());
    return std::move(fiber->_stack);
}

ISOLINE_FIBER_SWITCH_SITE void Fiber::switchIntoFiber() noexcept
{
    _sanitizer.beforeSwitchIn(_stack);
    _switcher->switchIn();
    _sanitizer.afterSwitchIn();
}

ISOLINE_FIBER_SWITCH_SITE void Fiber::switchOutOfFiber() noexcept
{
    _sanitizer.beforeSwitchOut(FiberDeparture::Suspends);
    _switcher->switchOut();
    _sanitizer.afterArrival();
}

ISOLINE_FIBER_SWITCH_SITE void Fiber::switchOutForGood() noexcept
{
    _sanitizer.beforeSwitchOut(FiberDeparture::Finishes);
    _switcher->switchOut();
    // A finished fiber is never switched in again.
    std::abort();
}

void Fiber::run(void* argument) noexcept
{
    // It never returns into the backend: its last switch is its own, right after the sanitizer is told, since
    // a frame that returned after it would run on the fake stack AddressSanitizer just freed, or pop
    // ThreadSanitizer's record of the resumer's calls.
    auto& fiber = *static_cast<Fiber*>(argument);
    fiber._sanitizer.afterArrival();
    fiber._entry(fiber);
    fiber._phase = Phase::Finished;
    fiber.switchOutForGood();
}

} // namespace isoline::fiber
