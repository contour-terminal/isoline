// SPDX-License-Identifier: Apache-2.0
#include "InterleavingScheduler.hpp"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <format>
#include <iostream>
#include <ranges>
#include <thread>
#include <utility>

namespace isoline::testing
{

namespace
{
    /// Whether a parked wait is done: its record left the queue, its store was interrupted, or its deadline
    /// passed at @p now. What IAtomicWaiter::park() returns on.
    [[nodiscard]] bool waitDone(runtime::WaitRecord const& record,
                                runtime::MonotonicTime until,
                                runtime::Interrupter const& interrupter,
                                runtime::MonotonicTime now) noexcept
    {
        return record.state.load(std::memory_order_acquire) != runtime::WaitState::Queued
               || interrupter.state() == runtime::InterruptState::Interrupted || now >= until;
    }

    /// Ends the process over a misuse of the scheduler, a programmer's error: a test harness asserts what the
    /// library would check as a precondition, and it cannot throw from a poll or a park.
    /// @param holds Whether the use is right.
    /// @param what What it requires, for the message.
    void require(bool holds, std::string_view what) noexcept
    {
        if (holds)
            return;
        std::cerr << std::format("InterleavingScheduler: {}\n", what);
        std::abort();
    }

    /// Whether @p site is a schedule point (PollSiteRow::schedulePoint).
    [[nodiscard]] bool isSchedulePoint(runtime::PollSite site) noexcept
    {
        return runtime::PollSiteTable[static_cast<std::size_t>(site)].schedulePoint
               == runtime::SchedulePoint::Yes;
    }

    /// How long a run waiting for an outside wake (OutsideWakes::Possible) sleeps on the wall clock between
    /// two checks of its parked waits: what an interrupt, which wakes nothing here, waits for at most.
    constexpr auto IdleSlice = std::chrono::milliseconds { 1 };
} // namespace

std::string_view describe(SchedulerError error) noexcept
{
    switch (error)
    {
        case SchedulerError::Deadlock: return "every agent left was parked with no deadline";
        case SchedulerError::DeadlineExceeded: return "the run had not ended by its deadline";
        case SchedulerError::AgentThrew: return "an agent's program threw";
    }
    return "an unknown scheduler error";
}

InterleavingScheduler::InterleavingScheduler(uint64_t seed,
                                             ScheduleChoice choice,
                                             uint32_t agents,
                                             OutsideWakes outsideWakes):
    _seed { seed },
    _choice { choice },
    _agentCount { agents },
    _outsideWakes { outsideWakes },
    _batons(agents)
{
    require(agents > 0, "a scheduler serializes one agent at least");
}

InterleavingScheduler::~InterleavingScheduler()
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _workers = Workers::Ending;
        for (auto& baton: _batons)
            baton.notify_all();
    }
    for (auto& worker: _threads)
        worker.join();
}

std::expected<std::vector<AgentObservation>, SchedulerError> InterleavingScheduler::run(
    std::span<AgentProgram const> programs, std::chrono::milliseconds deadline)
{
    require(programs.size() == _agentCount, "a run has one program per agent");
    require(!exhausted(), "an exhausted exploration has no schedule left to run");
    {
        auto const lock = std::scoped_lock { _mutex };
        _slots.assign(_agentCount, Slot {});
        _observations.assign(_agentCount, AgentObservation {});
        _current = NoAgent;
        _failure.reset();
        _enlisted.clear();
        _trace.clear();
        _random = _seed;
        _depth = 0;
        _clock.emplace();
        _programs = programs;
        ++_generation;
        giveBaton(Handover::Start, runtime::PollSite::FunctionEntry, 0);
        for (auto& baton: _batons)
            baton.notify_all();
    }
    // The agents' threads are made by the first run and serve every later one: an exhaustive exploration
    // runs tens of thousands of schedules.
    if (_threads.empty())
        for (auto const agent: std::views::iota(uint32_t { 0 }, _agentCount))
            _threads.emplace_back([this, agent] { serveAgent(agent); });
    {
        auto lock = std::unique_lock { _mutex };
        if (!awaitEnd(lock, deadline))
        {
            if (!_failure)
                abortRun(SchedulerError::DeadlineExceeded);
            if (!awaitEnd(lock, deadline))
            {
                std::cerr << std::format("InterleavingScheduler: an agent did not end within {} ms of its "
                                         "interrupt; aborting, as a running agent is never detached\n",
                                         deadline.count());
                std::abort();
            }
        }
    }
    if (_choice == ScheduleChoice::Exhaustive)
        advanceExploration();
    auto const lock = std::scoped_lock { _mutex };
    if (_failure)
        return std::unexpected { *_failure };
    return std::move(_observations);
}

void InterleavingScheduler::enlist(std::shared_ptr<runtime::Interrupter> interrupter)
{
    auto const lock = std::scoped_lock { _mutex };
    if (_failure)
        interrupter->interrupt();
    _enlisted.push_back(std::move(interrupter));
}

std::optional<SchedulerError> InterleavingScheduler::failure() const
{
    auto const lock = std::scoped_lock { _mutex };
    return _failure;
}

void InterleavingScheduler::onPoll(runtime::PollSite site) noexcept
{
    if (!isSchedulePoint(site))
        return;
    auto lock = std::unique_lock { _mutex };
    auto const agent = _current;
    // A poll outside a run, or of an agent running freely once the run ends early, schedules nothing.
    if (_failure || agent == NoAgent)
        return;
    _slots[agent].state = AgentState::Runnable;
    handOff(Handover::SchedulePoint, site);
    awaitBaton(lock, agent);
}

void InterleavingScheduler::Waiter::park(runtime::WaitRecord& record,
                                         runtime::ParkDeadline const& deadline,
                                         runtime::Interrupter const& interrupter) noexcept
{
    _scheduler->park(record, deadline.until, interrupter);
}

void InterleavingScheduler::Waiter::unpark(runtime::WaitRecord& record) noexcept
{
    _scheduler->unpark(record);
}

void InterleavingScheduler::park(runtime::WaitRecord& record,
                                 runtime::MonotonicTime until,
                                 runtime::Interrupter const& interrupter)
{
    auto lock = std::unique_lock { _mutex };
    while (!_failure && !waitDone(record, until, interrupter, _clock->now()))
    {
        auto const agent = _current;
        _slots[agent] = Slot {
            .state = AgentState::Parked, .record = &record, .until = until, .interrupter = &interrupter
        };
        handOff(Handover::Park, runtime::PollSite::AtomicWait);
        awaitBaton(lock, agent);
    }
    // Once the run ends early, every enlisted store was interrupted, so its wait is done: a store whose wait
    // is not would park again at once, and again, spinning where no deadline ends it.
    require(waitDone(record, until, interrupter, _clock->now()),
            "a store parked in a run that ended early, but its interrupter was never enlisted (enlist())");
}

void InterleavingScheduler::unpark(runtime::WaitRecord const& record)
{
    // Called by the running agent's notify, under its stripe's lock, which the scheduler never takes.
    auto const lock = std::scoped_lock { _mutex };
    for (auto& slot: _slots)
        if (slot.state == AgentState::Parked && slot.record == &record)
            slot = Slot { .state = AgentState::Runnable };
    // A notify from outside the run, every agent of which is parked: the woken one runs at once.
    if (idle())
        resumeIdle();
}

void InterleavingScheduler::serveAgent(uint32_t agent)
{
    auto lock = std::unique_lock { _mutex };
    auto served = uint64_t { 0 };
    while (true)
    {
        // A run's agent begins once its run began and it holds the baton (or the run is ending early).
        _batons[agent].wait(lock, [&] {
            return _workers == Workers::Ending
                   || (_generation != served && (_failure.has_value() || _current == agent));
        });
        if (_workers == Workers::Ending)
            return;
        served = _generation;
        auto const& program = _programs[agent];
        lock.unlock();
        auto observation = AgentObservation {};
        try
        {
            observation = program.body(*this);
        }
        catch (...)
        {
            auto const failed = std::scoped_lock { _mutex };
            if (!_failure)
                abortRun(SchedulerError::AgentThrew);
        }
        lock.lock();
        _observations[agent] = std::move(observation);
        _slots[agent] = Slot { .state = AgentState::Finished };
        handOff(Handover::Finish, runtime::PollSite::FunctionEntry);
    }
}

void InterleavingScheduler::handOff(Handover cause, runtime::PollSite site)
{
    if (_failure)
    {
        if (allFinished())
            _ended.notify_all();
        return;
    }
    wakeFinishedWaits();
    if (auto const starting = std::ranges::find(_slots, AgentState::Starting, &Slot::state);
        starting != _slots.end())
    {
        giveBaton(cause, site, static_cast<uint32_t>(starting - _slots.begin()));
        return;
    }
    auto candidates = runnableAgents();
    if (candidates.empty())
    {
        auto earliest = std::optional<runtime::MonotonicTime> {};
        for (auto const& slot: _slots)
            if (slot.state == AgentState::Parked)
                earliest = std::min(earliest.value_or(slot.until), slot.until);
        if (!earliest)
        {
            giveBaton(cause, site, NoAgent);
            _ended.notify_all();
            return;
        }
        if (_outsideWakes == OutsideWakes::Possible)
        {
            // Nothing is a deadlock while something outside may still wake an agent, and virtual time must
            // not outrun that: run() waits for a wake, on the wall clock (awaitEnd()).
            giveBaton(cause, site, NoAgent);
            _ended.notify_all();
            return;
        }
        if (*earliest == runtime::MonotonicForever)
        {
            giveBaton(cause, site, NoAgent);
            abortRun(SchedulerError::Deadlock);
            return;
        }
        // Every agent left is parked: virtual time jumps to the earliest deadline, which times its wait out.
        _clock->advance(earliest->nanoseconds - _clock->now().nanoseconds);
        wakeFinishedWaits();
        candidates = runnableAgents();
    }
    giveBaton(cause, site, candidates[choose(static_cast<uint32_t>(candidates.size()))]);
}

void InterleavingScheduler::giveBaton(Handover cause, runtime::PollSite site, uint32_t next)
{
    _trace.push_back(ScheduleStep { .from = _current,
                                    .cause = cause,
                                    .site = site,
                                    .to = next,
                                    .virtualNanoseconds = _clock->now().nanoseconds });
    _current = next;
    if (next != NoAgent)
        _batons[next].notify_one();
}

bool InterleavingScheduler::awaitEnd(std::unique_lock<std::mutex>& lock, std::chrono::milliseconds timeout)
{
    auto const end = std::chrono::steady_clock::now() + timeout;
    while (!allFinished())
    {
        if (!idle())
        {
            // Woken when the run ends, or when it becomes idle and must wait in slices instead.
            if (_ended.wait_until(lock, end) == std::cv_status::timeout)
                return allFinished();
            continue;
        }
        auto const before = std::chrono::steady_clock::now();
        if (before >= end)
            return false;
        _ended.wait_until(lock, std::min(end, before + IdleSlice));
        if (!idle())
            continue;
        // Virtual time passes as the wall clock did, so a parked wait times out when it would unscheduled.
        _clock->advance(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - before)
                .count()));
        resumeIdle();
    }
    return true;
}

bool InterleavingScheduler::idle() const
{
    return _outsideWakes == OutsideWakes::Possible && !_failure && _current == NoAgent && !allFinished();
}

void InterleavingScheduler::resumeIdle()
{
    wakeFinishedWaits();
    if (auto const candidates = runnableAgents(); !candidates.empty())
        giveBaton(Handover::Wake,
                  runtime::PollSite::AtomicWait,
                  candidates[choose(static_cast<uint32_t>(candidates.size()))]);
}

void InterleavingScheduler::awaitBaton(std::unique_lock<std::mutex>& lock, uint32_t agent)
{
    _batons[agent].wait(lock, [this, agent] { return _failure.has_value() || _current == agent; });
}

void InterleavingScheduler::wakeFinishedWaits()
{
    auto const now = _clock->now();
    for (auto& slot: _slots)
        if (slot.state == AgentState::Parked && waitDone(*slot.record, slot.until, *slot.interrupter, now))
            slot = Slot { .state = AgentState::Runnable };
}

std::vector<uint32_t> InterleavingScheduler::runnableAgents() const
{
    auto agents = std::vector<uint32_t> {};
    for (auto const agent: std::views::iota(uint32_t { 0 }, _agentCount))
        if (_slots[agent].state == AgentState::Runnable)
            agents.push_back(agent);
    return agents;
}

uint32_t InterleavingScheduler::choose(uint32_t options)
{
    // A choice of one is no choice: it draws nothing and is no step of an exploration.
    if (options == 1)
        return 0;
    if (_choice == ScheduleChoice::Seeded)
    {
        // SplitMix64: the same sequence on every platform, which std's distributions do not promise.
        _random += 0x9E37'79B9'7F4A'7C15;
        auto mixed = _random;
        mixed = (mixed ^ (mixed >> 30U)) * 0xBF58'476D'1CE4'E5B9;
        mixed = (mixed ^ (mixed >> 27U)) * 0x94D0'49BB'1331'11EB;
        return static_cast<uint32_t>((mixed ^ (mixed >> 31U)) % options);
    }
    if (_depth == _path.size())
        _path.push_back(Choice { .taken = 0, .options = options });
    // Replaying the schedule's prefix: the same choices must offer the same options, or the programs do not
    // run alike under the same schedule.
    require(_path[_depth].options == options,
            "a schedule's replayed choice offers other options: the programs do not run alike");
    return _path[_depth++].taken;
}

void InterleavingScheduler::abortRun(SchedulerError error)
{
    _failure = error;
    for (auto const& interrupter: _enlisted)
        interrupter->interrupt();
    for (auto& baton: _batons)
        baton.notify_all();
    _ended.notify_all();
}

bool InterleavingScheduler::allFinished() const
{
    return std::ranges::all_of(_slots, [](Slot const& slot) { return slot.state == AgentState::Finished; });
}

void InterleavingScheduler::advanceExploration()
{
    // The next schedule in depth-first order: the last choice with an option left takes the next one, and
    // every choice after it starts over.
    _path.resize(std::min(_path.size(), _depth));
    while (!_path.empty() && _path.back().taken + 1 == _path.back().options)
        _path.pop_back();
    if (_path.empty())
    {
        _exploration = Exploration::Done;
        return;
    }
    ++_path.back().taken;
}

} // namespace isoline::testing
