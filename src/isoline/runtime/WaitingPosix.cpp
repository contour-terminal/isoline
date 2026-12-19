// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/WaitingPosix.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <new>
#include <optional>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace isoline::runtime
{

namespace
{
    /// The longest a poll() blocks, in milliseconds: a day, after which a parked wait re-checks and polls
    /// again.
    constexpr auto LongestPollMilliseconds = int64_t { 86'400'000 };

    /// Makes @p descriptor non-blocking and close-on-exec.
    /// @return Whether both flags were set.
    [[nodiscard]] bool configure(int descriptor) noexcept
    {
        auto const statusFlags = ::fcntl(descriptor, F_GETFL);
        auto const descriptorFlags = ::fcntl(descriptor, F_GETFD);
        return statusFlags >= 0 && descriptorFlags >= 0
               && ::fcntl(descriptor, F_SETFL, statusFlags | O_NONBLOCK) == 0
               && ::fcntl(descriptor, F_SETFD, descriptorFlags | FD_CLOEXEC) == 0;
    }

    // uncovered-begin(host-refusal)
    /// Closes both ends of a pipe no waiter could be made of, and refuses.
    /// @param descriptors The pipe's ends.
    /// @return HostResources.
    [[nodiscard]] std::unexpected<ParkWakeError> refuseClosing(WakeDescriptors descriptors) noexcept
    {
        ::close(descriptors.readEnd);
        ::close(descriptors.writeEnd);
        return std::unexpected { ParkWakeError::HostResources };
    }
    // uncovered-end(host-refusal)
} // namespace

DescriptorParkWake::DescriptorParkWake(IMonotonicClock const& clock,
                                       ParkSpin spin,
                                       WakeDescriptors descriptors,
                                       uint8_t signalBytes) noexcept:
    ParkWakeWaiter { clock, spin }, _descriptors { descriptors }, _signalBytes { signalBytes }
{
}

DescriptorParkWake::~DescriptorParkWake()
{
    ::close(_descriptors.readEnd);
    if (_descriptors.writeEnd != _descriptors.readEnd)
        ::close(_descriptors.writeEnd);
}

uint32_t DescriptorParkWake::arm() noexcept
{
    // Clear the latch, then drain: a wake after the exchange writes again, and the exchange, a
    // read-modify-write ordered after every earlier wake's, makes their record states visible to the check
    // that follows.
    _latched.exchange(false, std::memory_order_acq_rel);
    auto drained = std::array<std::byte, 64> {};
    while (::read(_descriptors.readEnd, drained.data(), drained.size()) > 0)
    {
    }
    return 0;
}

void DescriptorParkWake::block(uint32_t /*ticket*/, std::optional<std::chrono::nanoseconds> timeout) noexcept
{
    auto milliseconds = -1;
    if (timeout)
    {
        // Rounded up, so a poll never returns before the deadline only to poll for nothing again.
        auto const rounded = std::chrono::ceil<std::chrono::milliseconds>(*timeout).count();
        milliseconds = static_cast<int>(std::min<int64_t>(rounded, LongestPollMilliseconds));
    }
    auto readable = pollfd { .fd = _descriptors.readEnd, .events = POLLIN, .revents = 0 };
    static_cast<void>(::poll(&readable, 1, milliseconds));
}

void DescriptorParkWake::signal() noexcept
{
    // async-signal-safe: begin
    if (!_latched.exchange(true, std::memory_order_acq_rel))
    {
        auto const savedErrno = errno;
        constexpr auto One = uint64_t { 1 };
        auto const written = ::write(_descriptors.writeEnd, &One, _signalBytes);
        static_cast<void>(written);
        errno = savedErrno;
    }
    // async-signal-safe: end
}

std::expected<std::shared_ptr<ParkWakeWaiter>, ParkWakeError> createPipeParkWake(IMonotonicClock const& clock,
                                                                                 ParkSpin spin) noexcept
{
    auto ends = std::array<int, 2> { -1, -1 };
    if (::pipe(ends.data()) != 0)
        return std::unexpected { ParkWakeError::HostResources }; // uncovered(host-refusal)
    auto const descriptors = WakeDescriptors { .readEnd = ends[0], .writeEnd = ends[1] };
    if (!configure(descriptors.readEnd) || !configure(descriptors.writeEnd))
        return refuseClosing(descriptors); // uncovered(host-refusal)
    try
    {
        return std::make_shared<DescriptorParkWake>(clock, spin, descriptors, uint8_t { 1 });
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(bad-alloc)
        return refuseClosing(descriptors);
    }
    // uncovered-end(bad-alloc)
}

} // namespace isoline::runtime
