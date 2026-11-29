// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>

#include <isoline/platform/FaultContext.hpp>

namespace isoline::execution::testing
{

/// A kernel access violation whose program counter is slow to read: what holds a fault inside the fault
/// handler's entry (which reads it after it loaded the handler) while a test destroys the handler.
class SlowFaultContext final: public platform::IFaultContext
{
  public:
    /// @param programCounter What programCounter() reports, after @p delay.
    /// @param delay How long programCounter() takes.
    explicit SlowFaultContext(std::uintptr_t programCounter,
                              std::chrono::milliseconds delay = std::chrono::milliseconds { 200 }) noexcept:
        _programCounter { programCounter }, _delay { delay }
    {
    }

    /// Whether the entry has asked for the program counter: it is in flight from then until it returns.
    [[nodiscard]] bool entered() const noexcept { return _entered->load(std::memory_order_seq_cst); }

    /// Whether programCounter() has returned. Destroying the handler waits for at least this: the entry
    /// is in flight until it returns, which is after.
    [[nodiscard]] bool left() const noexcept { return _left->load(std::memory_order_seq_cst); }

    /// Waits until entered(), at most @p timeout.
    /// @return entered().
    [[nodiscard]] bool waitUntilEntered(std::chrono::seconds timeout = std::chrono::seconds { 10 }) const
    {
        auto const deadline = std::chrono::steady_clock::now() + timeout;
        while (!entered() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        return entered();
    }

    [[nodiscard]] platform::FaultKind kind() const noexcept override
    {
        return platform::FaultKind::AccessViolation;
    }
    [[nodiscard]] platform::FaultOrigin origin() const noexcept override
    {
        return platform::FaultOrigin::Kernel;
    }
    [[nodiscard]] std::uintptr_t programCounter() const noexcept override
    {
        _entered->store(true, std::memory_order_seq_cst);
        std::this_thread::sleep_for(_delay);
        _left->store(true, std::memory_order_seq_cst);
        return _programCounter;
    }
    [[nodiscard]] std::uintptr_t faultAddress() const noexcept override { return 0; }
    [[nodiscard]] std::uintptr_t generalRegister(uint8_t /*number*/) const noexcept override { return 0; }
    void redirect(std::uintptr_t /*programCounter*/) noexcept override {}

  private:
    std::uintptr_t _programCounter;
    std::chrono::milliseconds _delay;
    /// Shared, so that programCounter(), which is const, sets it.
    std::shared_ptr<std::atomic<bool>> _entered = std::make_shared<std::atomic<bool>>(false);
    /// Shared alike: set once programCounter() is about to return.
    std::shared_ptr<std::atomic<bool>> _left = std::make_shared<std::atomic<bool>>(false);
};

/// Runs @p work on a thread of its own and waits for it at most @p timeout.
/// @return Whether it finished in time; when it did not, its thread is left running (detached), so that a
///         test fails a named check rather than at ctest's timeout.
template <typename Work>
[[nodiscard]] bool finishesWithin(std::chrono::seconds timeout, Work work)
{
    auto finished = std::make_shared<std::atomic<bool>>(false);
    auto thread = std::thread { [finished, work = std::move(work)]() mutable {
        work();
        finished->store(true, std::memory_order_seq_cst);
    } };
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    while (!finished->load(std::memory_order_seq_cst) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    if (!finished->load(std::memory_order_seq_cst))
    {
        thread.detach();
        return false;
    }
    thread.join();
    return true;
}

} // namespace isoline::execution::testing
