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

/// How often a guest stops, by what a debugger that steps through every instruction reports it as.
struct StopCounts
{
    uint64_t instructions = 0; ///< Before an instruction, throws among them.
    uint64_t entries = 0;      ///< Before an outermost call's first instruction, unless that one throws.
    uint64_t throws = 0;       ///< Before an instruction that throws an exception.
    uint64_t traps = 0;        ///< At a trap.

    /// Equal when all are.
    [[nodiscard]] bool operator==(StopCounts const&) const = default;
};

/// Counts a guest's stops as its engine tells them (StopRelay), without a debugger: what a debugger must
/// report. No host function calls the guest again, as a debugger reports a trap that passes through one only
/// once.
class StopCounter final: public IStopObserver
{
  public:
    void stopped(runtime::Store& /*store*/,
                 runtime::IDebuggedInvocation const& invocation,
                 uint32_t /*depth*/) override
    {
        ++_counts.instructions;
        // As a debugger names the stop: a throw goes before an entry.
        if (invocation.thrownTag())
            ++_counts.throws;
        else if (_enters)
            ++_counts.entries;
        _enters = false;
    }
    void ended(runtime::IDebuggedInvocation const& /*invocation*/) noexcept override { _enters = true; }
    void trapped() noexcept override { ++_counts.traps; }

    /// The counts so far.
    [[nodiscard]] StopCounts const& counts() const noexcept { return _counts; }

  private:
    StopCounts _counts;
    bool _enters = true; ///< Whether the next stop is an outermost call's first.
};

/// What a test falsifies in what a SteppingHandler sees, to show that it is found.
enum class PlantedFault : uint8_t
{
    None,        ///< Nothing.
    LostStop,    ///< The stop is not counted, as if the debugger had not reported it.
    LostEntry,   ///< The stop, an entry, is taken for a step.
    WrongValue,  ///< A value shown there is not the engine's.
    WrongReason, ///< The stop is taken for a throw where it is none, or the other way round.
};

/// A falsified stop.
struct SteppingPlant
{
    PlantedFault fault = PlantedFault::LostStop; ///< What is false.
    uint64_t stop = 0;                           ///< The stop, from 0, counting those before an instruction.
};

/// What a SteppingHandler does.
struct SteppingOptions
{
    TraceOptions stops {};                 ///< Which stops it reads; it steps to every one.
    std::optional<SteppingPlant> plant {}; ///< What a test falsifies; none otherwise.
};

/// What the handlers of a run saw, one per agent.
class SteppingReport
{
  public:
    /// Adds what one handler saw, from any thread.
    /// @param counts How often its guest stopped.
    /// @param read At how many of those stops it read the guest.
    /// @param bound What ended its reading of every stop.
    /// @param wrong The first value or position it was shown wrong; none where all were right.
    void add(StopCounts const& counts, uint64_t read, ReadingBound bound, std::optional<std::string> wrong);

    /// How often the guests stopped, once every agent ended.
    [[nodiscard]] StopCounts const& counts() const noexcept { return _counts; }

    /// At how many stops they were read, once every agent ended.
    [[nodiscard]] uint64_t read() const noexcept { return _read; }

    /// What ended the reading of every stop, of an agent for which something did.
    [[nodiscard]] ReadingBound bound() const noexcept { return _bound; }

    /// A value or a position that was shown wrong, once every agent ended; none where all were right.
    [[nodiscard]] std::optional<std::string> const& wrong() const noexcept { return _wrong; }

  private:
    std::mutex _mutex;
    StopCounts _counts;
    uint64_t _read = 0;
    ReadingBound _bound = ReadingBound::None;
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
    /// @param options Which stops it reads, and what a test falsifies.
    explicit SteppingHandler(AtStop atStop, SteppingOptions const& options = {}) noexcept:
        _atStop { atStop }, _plant { options.plant }, _sampler { options.stops }
    {
    }

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override;

    /// How often the guest stopped.
    [[nodiscard]] StopCounts const& counts() const noexcept { return _counts; }

    /// At how many stops, traps among them, it read the guest.
    [[nodiscard]] uint64_t read() const noexcept { return _read; }

    /// What ended the reading of every stop.
    [[nodiscard]] ReadingBound bound() const noexcept { return _sampler.bound(); }

    /// The first value or position shown wrong; none where all were right.
    [[nodiscard]] std::optional<std::string> const& wrong() const noexcept { return _wrong; }

  private:
    AtStop _atStop;
    std::optional<SteppingPlant> _plant;
    StopCounts _counts;
    uint64_t _read = 0;
    uint64_t _valuesRead = 0; ///< Over every stop, for the sampler.
    StopSampler _sampler;
    StackSweep _sweep;
    std::optional<std::string> _wrong;
};

} // namespace isoline::spectest
