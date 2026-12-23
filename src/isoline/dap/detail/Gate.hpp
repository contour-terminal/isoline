// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>

#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/detail/Events.hpp>
#include <isoline/dap/detail/StopFilter.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/json/Value.hpp>

/// @file
/// The gate between the session's thread and the guest's: it parks the guest's thread, and hands the paused
/// guest and the debugger over. tests/dap/gate_model.py is its model, and GateWalk_test.cpp walks this code
/// as that script walks the model.

namespace isoline::dap::detail
{

/// What the guest's thread does.
enum class GateState : uint8_t
{
    NotStarted, ///< It loads the program, or waits to start it.
    Running,    ///< It runs guest code, or waits between two turns.
    Parked,     ///< It waits, at a stop or between two turns: the session has the debugger to itself.
    Released,   ///< It may go on, and has not yet.
    Ended,      ///< It runs no guest code any more.
};

/// What the guest's thread is to load.
struct LaunchOrder
{
    json::Value arguments {};            ///< The launch request's.
    Stops entry = Stops::No;             ///< Whether the program's first instruction is a stop.
    Debugging debugging = Debugging::On; ///< Whether anything but a pause is.
};

/// Whether a park was asked for.
enum class ParkAsked : uint8_t
{
    Needless, ///< The guest's thread is parked, and the session is told or was, or it will never run again.
    Asked,    ///< It was; the caller also requests a pause of the debugger, and wakes the guest.
};

/// Whether the guest ran before it was to end.
enum class Ran : uint8_t
{
    Never, ///< It never will: this is its end.
    Yes,
};

/// The rules of the gate, without a lock: each function is one step of one of the two threads.
///
/// *Park wanted* and *ending* are the gate's own flags. The debugger's request is a third thing, apart from
/// both: an instruction stops only for that request or for a breakpoint, while betweenTurns() reads *park
/// wanted*. A park at a stop uses the request up, a park between turns leaves it standing.
class GateRules
{
  public:
    // The session's steps.

    /// Lets the guest run. Precondition: it has not started and is not to end.
    void start() noexcept;

    /// Asks for a park at the next stop, or between two turns.
    [[nodiscard]] ParkAsked askForPark() noexcept;

    /// Lets the parked guest go on. Precondition: it is parked.
    /// @param how How it goes on from a stop; between two turns it does not matter.
    void release(debug::Resume how) noexcept;

    /// Has the guest end: nothing parks from now on, and a parked guest is released to its end.
    /// @return Whether it ever ran; if it never did, the caller tells the session of the end.
    [[nodiscard]] Ran beginEnding() noexcept;

    // The guest's steps.

    /// The guest stopped.
    /// @return How it goes on at once; nothing where it is parked now, and the caller tells the session.
    [[nodiscard]] std::optional<debug::Resume> stopped(debug::StopReason reason);

    /// The guest is between two turns.
    /// @return Whether it goes on; nothing where it is parked now, and the caller tells the session.
    [[nodiscard]] std::optional<Turn> betweenTurns() noexcept;

    /// The parked guest looks whether it was released, and goes on if so.
    /// @return How; nothing where it was not.
    [[nodiscard]] std::optional<debug::Resume> leave();

    /// The guest ended.
    void ended() noexcept;

    // What is so now.

    [[nodiscard]] GateState state() const noexcept { return _state; }
    [[nodiscard]] bool isParkWanted() const noexcept { return _wanted == Wanted::Park; }
    [[nodiscard]] bool isEnding() const noexcept { return _course == Course::Ending; }

  private:
    /// What the session wants of the running guest.
    enum class Wanted : uint8_t
    {
        Nothing,
        Park,
    };

    /// Whether the guest is to end.
    enum class Course : uint8_t
    {
        GoingOn,
        Ending,
    };

    void park(std::optional<debug::StopReason> reason) noexcept;

    /// How a guest that is to end goes on from a stop. A trap ends its call anyway, and ends it as what it
    /// is.
    [[nodiscard]] static debug::Resume toTheEnd(std::optional<debug::StopReason> reason);

    GateState _state = GateState::NotStarted;
    Wanted _wanted = Wanted::Nothing;
    Course _course = Course::GoingOn;
    std::optional<debug::StopReason> _reason {}; ///< Why the parked guest stopped; none between turns.
    debug::Resume _resume {};                    ///< How the released guest goes on.
};

/// What makes a running guest stop, or end. Each may be called on any thread at any time, before there is a
/// guest and after it is gone too, and does nothing then.
class IGuestSignals
{
  public:
    virtual ~IGuestSignals() = default;

    virtual void requestPause() noexcept = 0; ///< debug::Debugger::requestPause().
    virtual void wake() noexcept = 0; ///< Has the debuggee call the gate soon: ends a wait for the host.
    virtual void end() noexcept = 0;  ///< Has the debuggee return soon: ends an atomic wait too.
};

/// The gate itself: GateRules between two threads. It holds nothing that belongs to a thread, as the guest's
/// side runs on fibers.
class Gate final: public IGuestGate
{
  public:
    /// @param events Where the session is told of a park and of the end; must outlive it.
    /// @param guest What makes the guest stop; must outlive it.
    Gate(Events& events, IGuestSignals& guest) noexcept: _events { &events }, _guest { &guest } {}

    // The session's thread. None of these waits.

    /// Has the guest's thread load the program.
    /// @param order What to load.
    void launch(LaunchOrder order);

    /// Lets the guest's thread run the loaded program.
    void start();

    /// Asks for the guest's thread to be parked; the session is told once it is.
    void askForPark();

    /// Lets the parked guest go on.
    /// @param how How, from a stop; between two turns it does not matter.
    void release(debug::Resume how);

    /// Has the guest end, in whatever state it is; the session is told once it has.
    void endGuest();

    /// The guest, while its thread is parked at a stop.
    /// @return It; null where the thread is not parked, or between two turns.
    [[nodiscard]] debug::PausedGuest* pausedGuest();

    // The guest's thread.

    /// Waits for launch().
    /// @return Its order; nothing where the session ended before.
    [[nodiscard]] std::optional<LaunchOrder> awaitLaunch();

    /// Waits for start().
    /// @return GoOn: run the program; or End, and there is no more to do.
    [[nodiscard]] Turn awaitStart();

    /// Parks the thread at a stop until the session lets it go on, unless the guest is to end.
    /// @param reason Why it stopped.
    /// @param guest The paused guest.
    /// @return How it goes on.
    [[nodiscard]] debug::Resume stopped(debug::StopReason reason, debug::PausedGuest* guest);

    [[nodiscard]] Turn betweenTurns() override;

    /// The program that ran is over.
    void guestEnded(GuestEnd how);

  private:
    /// Tells the session of the park the rules made, and waits for the release.
    /// @param lock The gate's lock, held.
    /// @param reason Why the guest stopped; none between turns.
    [[nodiscard]] debug::Resume awaitRelease(std::unique_lock<std::mutex>& lock,
                                             std::optional<debug::StopReason> reason);

    Events* _events;       ///< Where the session is told.
    IGuestSignals* _guest; ///< What makes the guest stop.

    std::mutex _mutex;                     ///< Guards what follows.
    std::condition_variable _changed;      ///< Notified when the guest's thread may go on.
    GateRules _rules;                      ///< What the threads do.
    std::optional<LaunchOrder> _launch {}; ///< A launch that was not taken yet.
    debug::PausedGuest* _paused = nullptr; ///< The guest, while its thread is parked at a stop.
};

} // namespace isoline::dap::detail
