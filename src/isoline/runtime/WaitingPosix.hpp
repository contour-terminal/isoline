// SPDX-License-Identifier: Apache-2.0
#pragma once

// The park-wake rows that park in poll() on a file descriptor (ParkWake::EventFd, ParkWake::Pipe): their
// shared waiter, for the hosts' row files (WaitingLinux.cpp, WaitingOtherPosix.cpp). Installed with
// runtime/'s other headers, as every header of the directory is (the module lint holds the set to it), but no
// embedder's API: only POSIX hosts define it.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>

#include <isoline/runtime/Waiting.hpp>

namespace isoline::runtime
{

/// The descriptors a row parks on: the end poll() reads, and the end a wake writes to; one descriptor for
/// both where the row has one (an eventfd).
struct WakeDescriptors
{
    int readEnd = -1;  ///< Polled for readability, and drained.
    int writeEnd = -1; ///< Written to by a wake.
};

/// A waiter parking in poll() on a descriptor; a wake writes to it through an exchange latch, so a burst of
/// wakes before a drain writes once.
class DescriptorParkWake final: public ParkWakeWaiter
{
  public:
    /// A waiter owning @p descriptors, which are non-blocking and close-on-exec.
    /// @param clock What it measures deadlines on.
    /// @param spin How long its park() spins before it first blocks.
    /// @param descriptors What it parks on and writes to; closed when it is destroyed.
    /// @param signalBytes What a wake writes: 8 bytes for an eventfd's counter, 1 for a pipe.
    DescriptorParkWake(IMonotonicClock const& clock,
                       ParkSpin spin,
                       WakeDescriptors descriptors,
                       uint8_t signalBytes) noexcept;

    DescriptorParkWake(DescriptorParkWake const&) = delete;
    DescriptorParkWake(DescriptorParkWake&&) = delete;
    DescriptorParkWake& operator=(DescriptorParkWake const&) = delete;
    DescriptorParkWake& operator=(DescriptorParkWake&&) = delete;
    ~DescriptorParkWake() override;

  protected:
    [[nodiscard]] uint32_t arm() noexcept override;
    void block(uint32_t ticket, std::optional<std::chrono::nanoseconds> timeout) noexcept override;
    void signal() noexcept override;

  private:
    WakeDescriptors _descriptors;
    uint8_t _signalBytes;
    std::atomic<bool> _latched { false }; ///< A wake wrote since the last arm(): the next wake need not.

    static_assert(std::atomic<bool>::is_always_lock_free,
                  "signal() exchanges the latch on an interrupt's wake, which must be async-signal-safe");
};

/// Makes a ParkWake::Pipe waiter: a pipe, both ends non-blocking and close-on-exec.
/// @param clock What it measures deadlines on.
/// @param spin How long its park() spins before it first blocks.
/// @return The waiter; or HostResources when the system refused the pipe.
[[nodiscard]] std::expected<std::shared_ptr<ParkWakeWaiter>, ParkWakeError> createPipeParkWake(
    IMonotonicClock const& clock, ParkSpin spin) noexcept;

} // namespace isoline::runtime
