// SPDX-License-Identifier: Apache-2.0
// Linux's park-wake rows: the futex and the eventfd, and the pipe every POSIX system has (WaitingPosix.cpp).

#include <isoline/runtime/WaitingLinux.hpp>

#include <sys/eventfd.h>
#include <sys/syscall.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <ctime>
#include <expected>
#include <memory>
#include <new>
#include <optional>
#include <span>

#include <unistd.h>

#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/WaitingPosix.hpp>
#include <linux/futex.h>

namespace isoline::runtime
{

namespace
{
    /// The longest a futex wait blocks: a day, after which a parked wait re-checks and waits again.
    constexpr auto LongestFutexWait = std::chrono::nanoseconds { std::chrono::hours { 24 } };

    std::expected<std::shared_ptr<ParkWakeWaiter>, ParkWakeError> createFutexParkWake(
        IMonotonicClock const& clock, ParkSpin spin) noexcept
    {
        try
        {
            return std::make_shared<FutexParkWake>(clock, spin);
        }
        catch (std::bad_alloc const&)
        {
            // uncovered-begin(bad-alloc)
            return std::unexpected { ParkWakeError::HostResources };
        }
        // uncovered-end(bad-alloc)
    }

    std::expected<std::shared_ptr<ParkWakeWaiter>, ParkWakeError> createEventFdParkWake(
        IMonotonicClock const& clock, ParkSpin spin) noexcept
    {
        auto const descriptor = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (descriptor < 0)
            return std::unexpected { ParkWakeError::HostResources }; // uncovered(host-refusal)
        try
        {
            // A wake adds 1 to the eventfd's 8-byte counter; a drain reads it back to 0.
            return std::make_shared<DescriptorParkWake>(
                clock,
                spin,
                WakeDescriptors { .readEnd = descriptor, .writeEnd = descriptor },
                uint8_t { 8 });
        }
        catch (std::bad_alloc const&)
        {
            // uncovered-begin(bad-alloc)
            ::close(descriptor);
            return std::unexpected { ParkWakeError::HostResources };
        }
        // uncovered-end(bad-alloc)
    }

    constexpr auto LinuxParkWakes = std::to_array<ParkWakeFactory>({
        { .wake = ParkWake::Futex, .create = &createFutexParkWake },
        { .wake = ParkWake::EventFd, .create = &createEventFdParkWake },
        { .wake = ParkWake::Pipe, .create = &createPipeParkWake },
    });
} // namespace

FutexParkWake::FutexParkWake(IMonotonicClock const& clock, ParkSpin spin) noexcept:
    ParkWakeWaiter { clock, spin }
{
}

uint32_t FutexParkWake::arm() noexcept
{
    return _word.load(std::memory_order_acquire);
}

void FutexParkWake::block(uint32_t ticket, std::optional<std::chrono::nanoseconds> timeout) noexcept
{
    auto relative = timespec {};
    auto* bound = static_cast<timespec*>(nullptr);
    if (timeout)
    {
        auto const sleep = std::min(*timeout, LongestFutexWait);
        auto const seconds = std::chrono::duration_cast<std::chrono::seconds>(sleep);
        relative.tv_sec = static_cast<time_t>(seconds.count());
        relative.tv_nsec = static_cast<long>((sleep - seconds).count());
        bound = &relative;
    }
    // Counted before FUTEX_WAIT compares the word: a signal either reads the count, and wakes, or bumped the
    // word before it, which the compare sees (FutexParkWake).
    //
    // WARNING: this seq_cst and signal()'s two are load-bearing (a Dekker pair: each side stores, then reads
    // the other's). Relaxing any of them lets arm64 reorder a store after the following load, and a wakeup
    // is lost. No test on x86 can show it (every locked instruction is a full fence), nor can qemu-user (it
    // emits x86's locked instructions for arm64's atomics); only native arm64 hardware can.
    _sleepers.fetch_add(1, std::memory_order_seq_cst);
    static_cast<void>(::syscall(SYS_futex, &_word, FUTEX_WAIT_PRIVATE, ticket, bound, nullptr, 0));
    _sleepers.fetch_sub(1, std::memory_order_seq_cst);
}

void FutexParkWake::signal() noexcept
{
    // WARNING: both orders below are load-bearing, with block()'s; relaxing either loses a wakeup on arm64,
    // which neither x86 nor qemu can show (see block()).
    // async-signal-safe: begin
    auto const savedErrno = errno;
    _word.fetch_add(1, std::memory_order_seq_cst);
    // No sleeper: a waiter not yet asleep sees the bumped word, so only a sleeping one needs FUTEX_WAKE.
    if (_sleepers.load(std::memory_order_seq_cst) != 0)
        static_cast<void>(::syscall(SYS_futex, &_word, FUTEX_WAKE_PRIVATE, INT_MAX, nullptr, nullptr, 0));
    errno = savedErrno;
    // async-signal-safe: end
}

std::span<ParkWakeFactory const> hostParkWakeFactories() noexcept
{
    return LinuxParkWakes;
}

} // namespace isoline::runtime
