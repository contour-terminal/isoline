// SPDX-License-Identifier: Apache-2.0
// A system without fibers of its own: the OS knows nothing of a fiber.
#include <optional>

#include <isoline/fiber/testing/OsFiberState.hpp>

namespace isoline::fiber::testing
{

std::optional<StackRange> osCurrentStackRange() noexcept
{
    return std::nullopt;
}

std::optional<ThreadFiberState> osThreadFiberState() noexcept
{
    return std::nullopt;
}

} // namespace isoline::fiber::testing
