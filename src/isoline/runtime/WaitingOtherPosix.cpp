// SPDX-License-Identifier: Apache-2.0
// The park-wake rows of a POSIX system other than Linux: the pipe (WaitingPosix.cpp).

#include <array>
#include <span>

#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/WaitingPosix.hpp>

namespace isoline::runtime
{

namespace
{
    constexpr auto PosixParkWakes = std::to_array<ParkWakeFactory>({
        { .wake = ParkWake::Pipe, .create = &createPipeParkWake },
    });
} // namespace

std::span<ParkWakeFactory const> hostParkWakeFactories() noexcept
{
    return PosixParkWakes;
}

} // namespace isoline::runtime
