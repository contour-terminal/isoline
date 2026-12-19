// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/testing/ManualWaitEnvironment.hpp>

namespace isoline::testing
{

/// How an InterleavingScheduler picks the agent that runs next at a choice.
enum class ScheduleChoice : uint8_t
{
    Seeded,     ///< By a PRNG of the scheduler's seed: the same seed, the same schedule.
    Exhaustive, ///< Each run takes the next schedule not run yet, until every one has run (exhausted()).
};

/// Why a scheduled run did not end as its programs did.
enum class SchedulerError : uint8_t
{
    Deadlock,         ///< Every agent left was parked with no deadline; each enlisted store was interrupted.
    DeadlineExceeded, ///< The run had not ended by its deadline; each enlisted store was interrupted.
    AgentThrew,       ///< An agent's program threw.
};

/// Whether anything outside a run's agents may wake one of them: a thread the scheduler does not serialize
/// notifying or interrupting a store the run parked.
enum class OutsideWakes : uint8_t
{
    None,     ///< Nothing may: every agent left parked with no deadline is a deadlock, and with one, virtual
              ///< time jumps to the earliest deadline.
    Possible, ///< Something may, as a spec script's own agent or another batch may: with every agent left
              ///< parked, the run waits on the wall clock for an outside wake or interrupt, virtual time
              ///< passing as the wall clock does, until a deadline passes or the run's own deadline does.
};

/// What a SchedulerError says, for a failure's message.
/// @param error The error.
/// @return Its text.
[[nodiscard]] std::string_view describe(SchedulerError error) noexcept;

/// What one agent observed: the values its program reports, in the program's own order.
struct AgentObservation
{
    std::vector<uint64_t> values; ///< The values, in order.

    bool operator==(AgentObservation const&) const = default;
};

class InterleavingScheduler;

/// One agent's program, run on a thread of its own while it holds the baton. It runs its stores with the
/// scheduler as their poll observer (StoreOptions::observer) and wait environment
/// (StoreOptions::waitEnvironment), and enlists each store's interrupter (InterleavingScheduler::enlist())
/// before it runs guest code there, so that a deadlock or a missed deadline can end it.
struct AgentProgram
{
    std::function<AgentObservation(InterleavingScheduler&)> body; ///< What the agent runs.
};

/// Why the agent holding the baton handed it on.
enum class Handover : uint8_t
{
    Start,         ///< The run began: no agent held the baton, and the first agent holds it.
    SchedulePoint, ///< It reached a schedule point (a PollSiteRow with SchedulePoint::Yes).
    Park,          ///< It parked in a wait.
    Finish,        ///< Its program returned.
    Wake,          ///< No agent held it (OutsideWakes::Possible, every agent left parked): one woke, from
                   ///< outside the run or by its deadline on the wall clock.
};

/// One handover of the baton: who held it, why it let it go, and who holds it next.
struct ScheduleStep
{
    uint32_t from = 0;                                         ///< The agent that held it.
    Handover cause = Handover::Start;                          ///< Why it let it go.
    runtime::PollSite site = runtime::PollSite::FunctionEntry; ///< SchedulePoint: where it polled.
    uint32_t to = 0;                                           ///< The agent that holds it next.
    uint64_t virtualNanoseconds = 0;                           ///< The virtual clock's reading then.

    bool operator==(ScheduleStep const&) const = default;
};

/// The agent a ScheduleStep names when no agent holds the baton next: the run is over.
inline constexpr auto NoAgent = uint32_t { 0xFFFF'FFFF };

/// Serializes several agents, each a program on a test-created thread with stores of its own, through one
/// baton (D10): only the agent holding it runs. At each schedule point the running agent hands the baton to
/// an agent the ScheduleChoice picks among the runnable ones, itself included, so the same programs and seed
/// give the same interleaving and the same observations on every engine.
///
/// It is each store's poll observer and its wait environment: its waiter parks an agent by handing the
/// baton on, and its clock is virtual. When every agent left is parked, virtual time jumps to the earliest
/// deadline; when none has one, the run is a deadlock, reported and ended rather than hung. Where something
/// outside the run may wake an agent (OutsideWakes::Possible), it waits for that instead.
///
/// The agents begin one at a time, in order, each running up to its first schedule point (or its first
/// park, or its end) before the first choice: what an agent does before it reaches guest code is no
/// interleaving worth exploring.
class InterleavingScheduler final: public runtime::IPollObserver, public runtime::IWaitEnvironment
{
  public:
    /// A scheduler of @p agents agents, choosing by @p choice.
    /// @param seed The PRNG's seed under ScheduleChoice::Seeded; ignored under Exhaustive.
    /// @param choice How it chooses.
    /// @param agents How many agents each run has; at least one (checked).
    /// @param outsideWakes Whether anything outside a run may wake its agents.
    InterleavingScheduler(uint64_t seed,
                          ScheduleChoice choice,
                          uint32_t agents,
                          OutsideWakes outsideWakes = OutsideWakes::None);

    InterleavingScheduler(InterleavingScheduler const&) = delete;
    InterleavingScheduler(InterleavingScheduler&&) = delete;
    InterleavingScheduler& operator=(InterleavingScheduler const&) = delete;
    InterleavingScheduler& operator=(InterleavingScheduler&&) = delete;
    ~InterleavingScheduler() override;

    /// Runs @p programs, one agent each, to their ends: under Seeded the schedule of the seed (every run the
    /// same), under Exhaustive the next schedule not run yet. Past @p deadline, or on a deadlock, every
    /// enlisted store is interrupted and the agents run freely to their ends; one that has not ended
    /// @p deadline after that is stuck where no poll reaches it, and the process aborts, as a thread that
    /// references the scheduler is never detached.
    /// @param programs The agents' programs, as many as the scheduler's agents (checked); under Exhaustive
    ///                 not exhausted() (checked).
    /// @param deadline How long the run may take, on the wall clock.
    /// @return Each agent's observation, by index; or why the run failed.
    [[nodiscard]] std::expected<std::vector<AgentObservation>, SchedulerError> run(
        std::span<AgentProgram const> programs, std::chrono::milliseconds deadline);

    /// Enlists the interrupter of a store the running agent runs, which a deadlock or a missed deadline
    /// interrupts. Called from the agent's program; interrupts at once once the run is ending.
    /// @param interrupter The store's interrupter.
    void enlist(std::shared_ptr<runtime::Interrupter> interrupter);

    /// Why the run in progress is ending early, if it is: what a program may report once its stores were
    /// interrupted.
    /// @return The failure; nullopt while the run goes as scheduled.
    [[nodiscard]] std::optional<SchedulerError> failure() const;

    /// The handovers of the latest run, in order.
    /// @return They; as long-lived as the next run().
    [[nodiscard]] std::span<ScheduleStep const> trace() const noexcept { return _trace; }

    /// Whether every schedule has run, under ScheduleChoice::Exhaustive; never under Seeded.
    [[nodiscard]] bool exhausted() const noexcept { return _exploration == Exploration::Done; }

    void onPoll(runtime::PollSite site) noexcept override;

    [[nodiscard]] runtime::IAtomicWaiter& waiter() noexcept override { return _waiter; }
    [[nodiscard]] runtime::IMonotonicClock const& clock() const noexcept override { return *_clock; }
    /// None: a parked agent sees its store's interrupt at the next handover, when the scheduler re-checks
    /// every parked agent.
    [[nodiscard]] std::shared_ptr<runtime::IInterruptWake> interruptWake() const noexcept override
    {
        return nullptr;
    }

  private:
    /// The waiter of the stores: parking hands the baton on.
    class Waiter final: public runtime::IAtomicWaiter
    {
      public:
        explicit Waiter(InterleavingScheduler& scheduler) noexcept: _scheduler { &scheduler } {}
        void park(runtime::WaitRecord& record,
                  runtime::ParkDeadline const& deadline,
                  runtime::Interrupter const& interrupter) noexcept override;
        void unpark(runtime::WaitRecord& record) noexcept override;

      private:
        InterleavingScheduler* _scheduler;
    };

    /// Where an agent stands.
    enum class AgentState : uint8_t
    {
        Starting, ///< It has not begun, or not yet reached its first handover.
        Runnable, ///< It may be given the baton.
        Parked,   ///< It waits: runnable again once its record left the queue, its store was interrupted, or
                  ///< its deadline passed.
        Finished, ///< Its program returned.
    };

    /// One agent of the run in progress.
    struct Slot
    {
        AgentState state = AgentState::Starting;
        runtime::WaitRecord const* record = nullptr;       ///< Parked: what it waits on.
        runtime::MonotonicTime until {};                   ///< Parked: its deadline.
        runtime::Interrupter const* interrupter = nullptr; ///< Parked: its store's.
    };

    /// Whether the agents' threads serve runs, or end.
    enum class Workers : uint8_t
    {
        Serving, ///< They wait for the next run.
        Ending,  ///< The scheduler is being destroyed.
    };

    /// Whether an exhaustive exploration has a schedule left to run.
    enum class Exploration : uint8_t
    {
        Exploring, ///< One is left: the next run takes it.
        Done,      ///< Every schedule ran.
    };

    /// One choice of an exhaustive exploration: which option it took, and of how many.
    struct Choice
    {
        uint32_t taken = 0;
        uint32_t options = 0;
    };

    void park(runtime::WaitRecord& record,
              runtime::MonotonicTime until,
              runtime::Interrupter const& interrupter);
    void unpark(runtime::WaitRecord const& record);
    /// Serves agent @p agent on its thread, run after run: waits for the baton, runs its program, hands the
    /// baton on; until the scheduler is destroyed.
    void serveAgent(uint32_t agent);
    /// Hands the baton on from the running agent, whose state is already set; under the lock.
    void handOff(Handover cause, runtime::PollSite site);
    /// Records a handover and gives @p next the baton; under the lock.
    void giveBaton(Handover cause, runtime::PollSite site, uint32_t next);
    /// Waits until every agent's program returned, at most @p timeout; while every agent left is parked
    /// (OutsideWakes::Possible), in slices, each re-checking the parked waits on the wall clock; under the
    /// lock.
    /// @return Whether every agent's program returned.
    [[nodiscard]] bool awaitEnd(std::unique_lock<std::mutex>& lock, std::chrono::milliseconds timeout);
    /// Whether the run waits for an outside wake: every agent left is parked, and none holds the baton
    /// (OutsideWakes::Possible); under the lock.
    [[nodiscard]] bool idle() const;
    /// Gives the baton to an agent whose wait is done, if one is, while idle(); under the lock.
    void resumeIdle();
    /// Waits until @p agent holds the baton, or the run is ending; under the lock.
    void awaitBaton(std::unique_lock<std::mutex>& lock, uint32_t agent);
    /// Makes every parked agent whose wait is done runnable; under the lock.
    void wakeFinishedWaits();
    /// The agents that may be given the baton, by index; under the lock.
    [[nodiscard]] std::vector<uint32_t> runnableAgents() const;
    /// Picks one of @p options; under the lock.
    [[nodiscard]] uint32_t choose(uint32_t options);
    /// Ends the run early for @p error: interrupts every enlisted store and lets every agent run; under the
    /// lock.
    void abortRun(SchedulerError error);
    /// Whether every agent's program returned; under the lock.
    [[nodiscard]] bool allFinished() const;
    /// Moves an exhaustive exploration on to the next schedule, after a run.
    void advanceExploration();

    uint64_t _seed;
    ScheduleChoice _choice;
    uint32_t _agentCount;
    OutsideWakes _outsideWakes;
    Waiter _waiter { *this };
    std::optional<runtime::testing::ManualClock> _clock { std::in_place }; ///< Reset by each run.

    mutable std::mutex _mutex;
    std::deque<std::condition_variable> _batons; ///< One per agent: what it waits for the baton on.
    std::condition_variable _ended;              ///< What run() waits for the agents' ends on.
    std::vector<Slot> _slots;
    std::span<AgentProgram const> _programs; ///< The run's programs, by agent.
    uint64_t _generation = 0;                ///< How many runs began: what tells a thread a run began.
    Workers _workers = Workers::Serving;
    std::vector<std::thread> _threads;           ///< One per agent, made by the first run; joined last.
    std::vector<AgentObservation> _observations; ///< By agent, as each program returned.
    uint32_t _current = NoAgent;                 ///< The agent holding the baton.
    std::optional<SchedulerError> _failure;      ///< Why the run is ending early: then the agents run freely.
    std::vector<std::shared_ptr<runtime::Interrupter>> _enlisted;
    std::vector<ScheduleStep> _trace;
    uint64_t _random = 0;                              ///< The PRNG's state (SplitMix64).
    std::vector<Choice> _path;                         ///< Exhaustive: the choices of the schedule running.
    std::size_t _depth = 0;                            ///< Exhaustive: how many choices this run made.
    Exploration _exploration = Exploration::Exploring; ///< Exhaustive: whether a schedule is left.
};

} // namespace isoline::testing
