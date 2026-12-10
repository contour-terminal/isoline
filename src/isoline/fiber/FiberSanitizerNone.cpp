// SPDX-License-Identifier: Apache-2.0
// A build without a sanitizer: no hook does anything.
#include <cstddef>
#include <span>

#include <isoline/fiber/FiberSanitizer.hpp>

namespace isoline::fiber
{

FiberSanitizer::FiberSanitizer() noexcept: _contexts {}
{
}

void FiberSanitizer::beforeSwitchIn(std::span<std::byte const> /*fiberStack*/) noexcept
{
}

void FiberSanitizer::afterSwitchIn() const noexcept
{
}

void FiberSanitizer::afterArrival() noexcept
{
}

void FiberSanitizer::beforeSwitchOut(FiberDeparture /*departure*/) noexcept
{
}

void FiberSanitizer::atDestruction() noexcept
{
}

} // namespace isoline::fiber
