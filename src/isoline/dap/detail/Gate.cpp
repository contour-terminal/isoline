// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Gate.hpp>

#include <utility>

#include <isoline/meta/Check.hpp>

namespace isoline::dap::detail
{

void GateRules::start() noexcept
{
    ISOLINE_PRECONDITION(_state == GateState::NotStarted && !isEnding());
    _state = GateState::Running;
}

ParkAsked GateRules::askForPark() noexcept
{
    // A parked guest was asked for before, or stopped by itself, and the session has yet to take that event.
    // A released one goes on first, so it is asked anew.
    if (isEnding() || (_state != GateState::Running && _state != GateState::Released))
        return ParkAsked::Needless;
    _wanted = Wanted::Park;
    return ParkAsked::Asked;
}

void GateRules::release(debug::Resume how) noexcept
{
    ISOLINE_PRECONDITION(_state == GateState::Parked);
    _state = GateState::Released;
    _resume = std::move(how);
}

Ran GateRules::beginEnding() noexcept
{
    _course = Course::Ending;
    _wanted = Wanted::Nothing;
    if (_state == GateState::NotStarted)
    {
        _state = GateState::Ended;
        return Ran::Never;
    }
    if (_state == GateState::Parked)
        _state = GateState::Released;
    return Ran::Yes;
}

std::optional<debug::Resume> GateRules::stopped(debug::StopReason reason)
{
    if (isEnding())
        return toTheEnd(reason);
    park(reason);
    return std::nullopt;
}

std::optional<Turn> GateRules::betweenTurns() noexcept
{
    if (isEnding())
        return Turn::End;
    if (!isParkWanted())
        return Turn::GoOn;
    park(std::nullopt);
    return std::nullopt;
}

std::optional<debug::Resume> GateRules::leave()
{
    if (_state != GateState::Released)
        return std::nullopt;
    _state = GateState::Running;
    // It may have been released to go on before it was to end.
    return isEnding() ? toTheEnd(_reason) : std::exchange(_resume, {});
}

void GateRules::ended() noexcept
{
    _state = GateState::Ended;
    _wanted = Wanted::Nothing;
}

void GateRules::park(std::optional<debug::StopReason> reason) noexcept
{
    _state = GateState::Parked;
    _wanted = Wanted::Nothing;
    _reason = reason;
}

debug::Resume GateRules::toTheEnd(std::optional<debug::StopReason> reason)
{
    return { .kind = reason == debug::StopReason::Trap ? debug::ResumeKind::Continue
                                                       : debug::ResumeKind::Terminate };
}

void Gate::launch(LaunchOrder order)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _launch = std::move(order);
    }
    _changed.notify_all();
}

void Gate::start()
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _rules.start();
    }
    _changed.notify_all();
}

void Gate::askForPark()
{
    {
        auto const lock = std::scoped_lock { _mutex };
        if (_rules.askForPark() == ParkAsked::Needless)
            return;
    }
    _guest->requestPause();
    _guest->wake();
}

void Gate::release(debug::Resume how)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _rules.release(std::move(how));
    }
    _changed.notify_all();
}

void Gate::endGuest()
{
    auto const ran = [&] {
        auto const lock = std::scoped_lock { _mutex };
        // Once ended, there is nothing to end, and the session was told.
        return _rules.state() == GateState::Ended ? std::nullopt : std::optional { _rules.beginEnding() };
    }();
    _changed.notify_all();
    if (ran == Ran::Never)
        _events->guestEnded(std::nullopt);
    if (ran != Ran::Yes)
        return;
    // The request is what ends a guest that stays in guest code: without it no instruction stops.
    _guest->requestPause();
    _guest->end();
}

debug::PausedGuest* Gate::pausedGuest()
{
    auto const lock = std::scoped_lock { _mutex };
    // Released, it is gone as soon as the guest's thread looks.
    return _rules.state() == GateState::Parked ? _paused : nullptr;
}

std::optional<LaunchOrder> Gate::awaitLaunch()
{
    auto lock = std::unique_lock { _mutex };
    _changed.wait(lock, [&] { return _launch.has_value() || _rules.isEnding(); });
    return _rules.isEnding() ? std::nullopt : std::exchange(_launch, std::nullopt);
}

Turn Gate::awaitStart()
{
    auto lock = std::unique_lock { _mutex };
    _changed.wait(lock, [&] { return _rules.state() != GateState::NotStarted; });
    return _rules.state() == GateState::Ended ? Turn::End : Turn::GoOn;
}

debug::Resume Gate::stopped(debug::StopReason reason, debug::PausedGuest* guest)
{
    auto lock = std::unique_lock { _mutex };
    if (auto const atOnce = _rules.stopped(reason); atOnce.has_value())
        return *atOnce;
    _paused = guest;
    return awaitRelease(lock, reason);
}

Turn Gate::betweenTurns()
{
    auto lock = std::unique_lock { _mutex };
    if (auto const atOnce = _rules.betweenTurns(); atOnce.has_value())
        return *atOnce;
    static_cast<void>(awaitRelease(lock, std::nullopt));
    return _rules.isEnding() ? Turn::End : Turn::GoOn;
}

void Gate::guestEnded(GuestEnd how)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _rules.ended();
    }
    _events->guestEnded(std::move(how));
}

debug::Resume Gate::awaitRelease(std::unique_lock<std::mutex>& lock, std::optional<debug::StopReason> reason)
{
    // Told under the gate's lock, so that no release comes before the event it answers. Events has a lock of
    // its own, which is never held when the gate's is taken.
    _events->parked(reason);
    auto how = std::optional<debug::Resume> {};
    _changed.wait(lock, [&] {
        how = _rules.leave();
        return how.has_value();
    });
    _paused = nullptr;
    return *std::move(how);
}

} // namespace isoline::dap::detail
