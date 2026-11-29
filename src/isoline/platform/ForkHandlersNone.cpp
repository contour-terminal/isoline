// SPDX-License-Identifier: Apache-2.0
// The row of a system without fork() (Windows): no child ever runs a handler.

#include <expected>

#include <isoline/platform/ForkHandlers.hpp>

namespace isoline::platform
{

std::expected<void, int> runInForkChildren(ForkChildHandler /*handler*/) noexcept
{
    return {};
}

} // namespace isoline::platform
