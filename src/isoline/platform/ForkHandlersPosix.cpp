// SPDX-License-Identifier: Apache-2.0
// The POSIX row: pthread_atfork's child handler.

#include <expected>

#include <pthread.h>

#include <isoline/platform/ForkHandlers.hpp>

namespace isoline::platform
{

std::expected<void, int> runInForkChildren(ForkChildHandler handler) noexcept
{
    if (auto const error = pthread_atfork(nullptr, nullptr, handler); error != 0)
        return std::unexpected { error }; // uncovered(atfork-refused)
    return {};
}

} // namespace isoline::platform
