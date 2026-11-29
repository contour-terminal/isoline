// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

/// What a long walk over a function asks whether to go on: the compile's cancellation, seen from the IR,
/// which knows no compile. The pass runner adapts the compile's CompileCancellation to it.
namespace isoline::compiler::intermediate
{

/// Whether a walk over a function goes on.
enum class WalkControl : uint8_t
{
    Continue, ///< Go on.
    Stop,     ///< Stop at the next step: the result is discarded.
};

/// Asked by a long walk over a function, every InterruptionPoll::Interval steps, whether to stop.
class IInterruption
{
  public:
    virtual ~IInterruption() = default;

    /// Whether the walk goes on.
    /// @return Continue, or Stop once the walk's result is no longer wanted.
    [[nodiscard]] virtual WalkControl control() const noexcept = 0;

  protected:
    IInterruption() = default;
    IInterruption(IInterruption const&) = default;
    IInterruption(IInterruption&&) = default;
    IInterruption& operator=(IInterruption const&) = default;
    IInterruption& operator=(IInterruption&&) = default;
};

/// An IInterruption asked once every Interval steps, as the compile's other polls are (every 65'536 IR
/// instructions of translation and the passes); none asked, never stopped.
class InterruptionPoll
{
  public:
    /// The steps between two questions.
    static constexpr auto Interval = uint64_t { 65'536 };

    /// A poll of @p interruption; of none when null.
    /// @param interruption What is asked; must outlive the poll.
    explicit InterruptionPoll(IInterruption const* interruption) noexcept: _interruption { interruption } {}

    /// Takes @p steps steps.
    /// @param steps How many.
    /// @return Stop once a question past Interval steps since the last was answered Stop; Continue before.
    [[nodiscard]] WalkControl take(uint64_t steps) noexcept
    {
        if (_control == WalkControl::Stop || _interruption == nullptr)
            return _control;
        _steps += steps;
        if (_steps < Interval)
            return WalkControl::Continue;
        _steps = 0;
        _control = _interruption->control();
        return _control;
    }

    /// Whether a question was answered Stop.
    [[nodiscard]] WalkControl control() const noexcept { return _control; }

  private:
    IInterruption const* _interruption;
    uint64_t _steps = 0;
    WalkControl _control = WalkControl::Continue;
};

} // namespace isoline::compiler::intermediate
