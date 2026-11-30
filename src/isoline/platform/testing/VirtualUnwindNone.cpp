// SPDX-License-Identifier: Apache-2.0
// The row of every platform whose unwinder a test does not drive: POSIX registers no unwind tables, and
// Windows arm64 waits on its encoding (P7 Task 5).
#include <cstddef>
#include <cstdint>
#include <vector>

#include <isoline/platform/testing/VirtualUnwind.hpp>

namespace isoline::platform::testing
{

VirtualUnwinding virtualUnwinding() noexcept
{
    return VirtualUnwinding::Unsupported;
}

HostSystem hostSystem() noexcept
{
    return HostSystem::Native;
}

std::vector<UnwoundFrame> unwindFromHere(uint64_t /*stopAt*/, std::size_t /*maximumFrames*/)
{
    return {};
}

uint32_t runUnderContinuingHandler(void (*body)(void*), void* context, uint32_t /*code*/)
{
    body(context);
    return 0;
}

void raiseContinuable(uint32_t /*code*/)
{
}

std::vector<SteppedBoundary> recordSteps(
    void (*body)(void*), void* context, uint64_t /*begin*/, uint64_t /*end*/, std::size_t /*maximum*/)
{
    body(context);
    return {};
}

} // namespace isoline::platform::testing
