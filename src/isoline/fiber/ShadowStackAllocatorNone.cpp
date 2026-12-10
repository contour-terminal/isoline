// SPDX-License-Identifier: Apache-2.0
// A system without shadow stacks a process can map for its fibers (every one but Linux; Windows' fibers get
// theirs from the OS): map() refuses, which only a process running on a shadow stack ever asks.
#include <cstdint>
#include <expected>

#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>

namespace isoline::fiber
{

std::expected<ShadowStackRegion, FiberError> SystemShadowStackAllocator::map(uint64_t /*bytes*/) noexcept
{
    return std::unexpected { FiberError::ShadowStackUnavailable };
}

void SystemShadowStackAllocator::unmap(ShadowStackRegion /*region*/) noexcept
{
}

} // namespace isoline::fiber
