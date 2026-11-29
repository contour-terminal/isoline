// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstdint>

#include <isoline/compiler/intermediate/Interruption.hpp>

/// IInterruptions for tests: one that answers one way, one that goes on for a while; both count how often
/// they were asked.
namespace isoline::compiler::intermediate::testing
{

/// Answers @p control every time it is asked.
class FixedInterruption final: public IInterruption
{
  public:
    /// An interruption that always answers @p control.
    /// @param control The answer.
    explicit FixedInterruption(WalkControl control) noexcept: _control { control } {}

    [[nodiscard]] WalkControl control() const noexcept override
    {
        _questions.fetch_add(1, std::memory_order_relaxed);
        return _control;
    }

    /// How often it was asked.
    [[nodiscard]] uint64_t questions() const noexcept { return _questions.load(std::memory_order_relaxed); }

  private:
    WalkControl _control;
    mutable std::atomic<uint64_t> _questions { 0 };
};

/// Answers Continue the first @p continues times it is asked, Stop after.
class StoppingInterruption final: public IInterruption
{
  public:
    /// An interruption that lets a walk go on @p continues times, then stops it.
    /// @param continues How many questions are answered Continue.
    explicit StoppingInterruption(uint64_t continues) noexcept: _continues { continues } {}

    [[nodiscard]] WalkControl control() const noexcept override
    {
        return _questions.fetch_add(1, std::memory_order_relaxed) < _continues ? WalkControl::Continue
                                                                               : WalkControl::Stop;
    }

    /// How often it was asked.
    [[nodiscard]] uint64_t questions() const noexcept { return _questions.load(std::memory_order_relaxed); }

  private:
    uint64_t _continues;
    mutable std::atomic<uint64_t> _questions { 0 };
};

} // namespace isoline::compiler::intermediate::testing
