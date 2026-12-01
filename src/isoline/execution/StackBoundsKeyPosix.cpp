// SPDX-License-Identifier: Apache-2.0
// ThreadStackBounds' answer key on POSIX systems: RLIMIT_STACK's soft limit, which the main thread's stack
// extends to, so that a changed limit (setrlimit) asks again; none where the limit cannot be read.

#include <sys/resource.h>

#include <cstdint>
#include <optional>

#include <isoline/execution/StackBounds.hpp>

namespace isoline::execution
{

std::optional<uint64_t> ThreadStackBounds::answerKey() const noexcept
{
    auto limit = rlimit {};
    if (::getrlimit(RLIMIT_STACK, &limit) != 0)
        return std::nullopt; // uncovered(stack-limit-refused)
    return static_cast<uint64_t>(limit.rlim_cur);
}

} // namespace isoline::execution
