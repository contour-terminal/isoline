// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

#include "StateTrace.hpp"
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>

namespace isoline::spectest
{

/// What the handlers of a run saw, one per agent.
class SteppingReport
{
  public:
    /// Adds what one handler saw, from any thread.
    /// @param stops How often its guest stopped.
    /// @param wrong The first value or position it was shown wrong; none where all were right.
    void add(uint64_t stops, std::optional<std::string> wrong);

    /// How often the guests stopped, once every agent ended.
    [[nodiscard]] uint64_t stops() const noexcept { return _stops; }

    /// A value or a position that was shown wrong, once every agent ended; none where all were right.
    [[nodiscard]] std::optional<std::string> const& wrong() const noexcept { return _wrong; }

  private:
    std::mutex _mutex;
    uint64_t _stops = 0;
    std::optional<std::string> _wrong;
};

/// A debugger's client that steps through every instruction, and reads all there is at each stop as any
/// client does, through debug::PausedGuest: the frames StackSweep names, their locals and operands, and what
/// is thrown. It holds each to what the engine itself shows (runtime::IDebuggedInvocation), which StateTrace
/// compares with the reference interpreter. A debugger of it asks for entries, traps and throws (Options).
class SteppingHandler final: public debug::IDebugHandler
{
  public:
    /// What its debugger must be made with.
    static constexpr auto Options = debug::DebuggerOptions { .entry = debug::StopAtEntry::Yes,
                                                             .traps = debug::StopOnTrap::Yes,
                                                             .throws = debug::StopOnThrow::Yes };

    /// @param atStop What it does before it reads.
    explicit SteppingHandler(AtStop atStop) noexcept: _atStop { atStop } {}

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override;

    /// How often the guest stopped before an instruction.
    [[nodiscard]] uint64_t stops() const noexcept { return _stops; }

    /// How often it stopped at a trap.
    [[nodiscard]] uint64_t traps() const noexcept { return _traps; }

    /// The first value or position shown wrong; none where all were right.
    [[nodiscard]] std::optional<std::string> const& wrong() const noexcept { return _wrong; }

  private:
    AtStop _atStop;
    uint64_t _stops = 0;
    uint64_t _traps = 0;
    StackSweep _sweep;
    std::optional<std::string> _wrong;
};

} // namespace isoline::spectest
