// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <memory>
#include <semaphore>
#include <utility>

#include <isoline/runtime/Interrupt.hpp>
#include <isoline/testing/JoiningThread.hpp>

namespace isoline::component::runtime::testing
{

/// Interrupts a store whose loop still waits once a deadline passed, so that a lost wake, or a call that
/// should have trapped and waits instead, fails its test rather than hanging the suite. Armed as it is
/// made, disarmed as it is destroyed: it lives for the scope it guards.
class Watchdog
{
  public:
    /// A watchdog that interrupts @p interrupter once @p deadline passed, unless destroyed before.
    /// @param interrupter The store's interrupter (Store::interrupter()), shared so that it outlives the
    /// store.
    /// @param deadline How long the guarded scope may take.
    Watchdog(std::shared_ptr<::isoline::runtime::Interrupter> interrupter,
             std::chrono::milliseconds deadline):
        _interrupter { std::move(interrupter) }, _deadline { deadline }
    {
    }

    Watchdog(Watchdog const&) = delete;
    Watchdog& operator=(Watchdog const&) = delete;
    Watchdog(Watchdog&&) = delete;
    Watchdog& operator=(Watchdog&&) = delete;
    ~Watchdog() { _done.release(); }

  private:
    std::shared_ptr<::isoline::runtime::Interrupter> _interrupter;
    std::chrono::milliseconds _deadline;
    std::binary_semaphore _done { 0 };
    ::isoline::testing::JoiningThread _thread { [this] {
        if (!_done.try_acquire_for(_deadline))
            _interrupter->interrupt();
    } };
};

} // namespace isoline::component::runtime::testing
