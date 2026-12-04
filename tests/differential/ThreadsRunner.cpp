// SPDX-License-Identifier: Apache-2.0
#include "ThreadsRunner.hpp"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "DifferentialRunner.hpp"
#include "ThreadsCpuClock.hpp"
#include "ThreadsSettle.hpp"
#include <CompiledFeatureSets.hpp>
#include <InterleavingScheduler.hpp>
#include <isoline/Features.hpp>
#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::differential
{

namespace
{

    /// The engine configuration @p participant runs a program under @p config with: the threads proposal
    /// on wasm3 (the part the compiler compiles, for the compiled engine), and for compiled code its CPU
    /// features, the observer's poll sites under the interleaving scheduler, which observes every atomic
    /// (D10), and in Deterministic mode the native stack the store's default limits need.
    [[nodiscard]] api::EngineConfig engineConfigOf(ThreadsParticipant const& participant,
                                                   ThreadsRunConfig const& config)
    {
        auto engineConfig = api::EngineConfig { .features = FeatureSet::wasm3().with(Feature::Threads),
                                                .engine = participant.engine,
                                                .dispatch = participant.dispatch,
                                                .mode = config.mode };
        engineConfig.parkSpin = config.parkSpin;
        if (participant.engine != runtime::ExecutionEngine::Compiled)
            return engineConfig;
        engineConfig.features = api::compiledPart(engineConfig.features);
        engineConfig.cpuFeatures = participant.cpuFeatures;
        if (config.execution == ThreadsExecution::Interleaved)
            engineConfig.observerPolls = compiler::ObserverPolls::Emitted;
        if (auto const rule = execution::hostFrameRule();
            rule && config.mode == runtime::ExecutionMode::Deterministic)
            engineConfig.nativeStackBytes = execution::requiredNativeStack(
                *rule, runtime::StoreLimits {}, compiler::machine::WideValues::No);
        return engineConfig;
    }

    /// Calls agent @p agent's export in @p instance and records how it ended in @p store.
    /// Asserts nothing: it runs on an agent's thread.
    [[nodiscard]] AgentObservation callAgent(api::Store const& store,
                                             api::Instance const& instance,
                                             uint32_t agent)
    {
        auto observation = AgentObservation {};
        auto const function = instance.function(ThreadsAgentExport);
        if (!function)
        {
            observation.trap = runtime::TrapCode::HostTrap;
            return observation;
        }
        auto results = std::vector<api::Value>(AgentResultCount);
        auto const arguments = std::vector<api::Value> { api::I32 { agent } };
        if (auto const called = instance.call(*function, arguments, results); !called)
        {
            auto const* const trap = std::get_if<api::Trap>(&called.error().detail);
            observation.trap = trap != nullptr ? trap->code : runtime::TrapCode::HostTrap;
        }
        else
            for (auto const index: std::views::iota(std::size_t { 0 }, AgentResultCount))
                observation.results[index] = std::get<api::I64>(results[index]).bits;
        observation.steps = store.used(api::Limit::Steps);
        return observation;
    }

    /// The agents' stores and instances, made on the calling thread before any agent runs.
    struct Agents
    {
        /// What the threads each agent's call runs on spend, every one enlisted for the call: the run's
        /// budget clock, unless a test gives another (ThreadsGuard::budgetClock). Outlives the agents.
        ThreadsCpuClock* cpu;
        std::deque<api::Store> stores {};
        std::vector<api::Instance> instances {};
        /// The stack of the thread each agent's call runs on: the build's host-stack row, and for compiled
        /// code the native stack its executor is granted besides, which the thread must hold (in
        /// Deterministic mode what the default limits' deepest call needs).
        std::size_t stackBytes = runtime::testing::SmallStackBytes;

        /// Calls agent @p agent on a thread of stackBytes (callAgent()), which the caller waits for: neither
        /// a scheduler's thread nor a std::thread has a stack of a size the caller chooses.
        /// @return What the agent did; nothing where no thread of stackBytes could start, which is the
        /// harness's failure (settleThreadsRun()), never the engine's.
        [[nodiscard]] std::optional<AgentObservation> call(std::size_t agent) const
        {
            auto observation = AgentObservation {};
            auto const ran = runtime::testing::runOnSmallStack(stackBytes, [&] {
                auto const enlisted = cpu->enlist();
                observation = callAgent(stores[agent], instances[agent], static_cast<uint32_t>(agent));
            });
            if (!ran)
                return std::nullopt;
            return observation;
        }
    };

    /// How often a BudgetWatch reads its clock, on the wall clock: how far past its budget a spinning run
    /// may go before it is interrupted, and how long a run that ends sooner waits for nothing.
    constexpr auto BudgetPollSlice = std::chrono::milliseconds { 5 };

    /// Where a BudgetWatch stands.
    enum class WatchState : uint8_t
    {
        Watching, ///< The run goes on, within its budget.
        Spent,    ///< The run spent its budget: every store was interrupted.
        Stopped,  ///< The run ended within its budget.
    };

    /// Interrupts every store of a run once the run has spent its budget of a clock (ThreadsGuard::budget),
    /// from the watch's construction to its destruction: a thread of its own that reads the clock every
    /// BudgetPollSlice, so that the run's own threads need not. Without a budget it watches nothing.
    class BudgetWatch
    {
      public:
        /// Watches @p agents' run against @p budget on @p clock, from now on.
        /// @param clock The clock the budget is measured on; outlives the watch.
        /// @param budget How much of it the run may spend; none, no limit.
        /// @param agents The run's stores, every one interrupted once it is spent.
        BudgetWatch(core::IClock const& clock,
                    std::optional<std::chrono::milliseconds> budget,
                    Agents const& agents):
            _clock { &clock },
            _end { clock.now() + budget.value_or(std::chrono::milliseconds {}) },
            _interrupters { interruptersOf(agents) },
            _thread { budget ? std::thread { [this] { watch(); } } : std::thread {} }
        {
        }

        BudgetWatch(BudgetWatch const&) = delete;
        BudgetWatch(BudgetWatch&&) = delete;
        BudgetWatch& operator=(BudgetWatch const&) = delete;
        BudgetWatch& operator=(BudgetWatch&&) = delete;

        ~BudgetWatch()
        {
            {
                auto const lock = std::scoped_lock { _mutex };
                if (_state == WatchState::Watching)
                    _state = WatchState::Stopped;
            }
            _changed.notify_all();
            if (_thread.joinable())
                _thread.join();
        }

        /// How a run that ended as @p failure says ended, once this watch saw it end: one whose stores were
        /// interrupted for spending the budget ended for that, whatever its agents made of the interrupt.
        /// @param failure How the run ended.
        /// @return Its failure.
        [[nodiscard]] RunFailure failureOf(RunFailure failure) const
        {
            auto const lock = std::scoped_lock { _mutex };
            if (failure == RunFailure::None && _state == WatchState::Spent)
                return RunFailure::Budget;
            return failure;
        }

      private:
        [[nodiscard]] static std::vector<std::shared_ptr<runtime::Interrupter>> interruptersOf(
            Agents const& agents)
        {
            auto interrupters = std::vector<std::shared_ptr<runtime::Interrupter>> {};
            for (auto const& store: agents.stores)
                interrupters.push_back(store.interrupter());
            return interrupters;
        }

        void watch()
        {
            auto lock = std::unique_lock { _mutex };
            while (
                !_changed.wait_for(lock, BudgetPollSlice, [this] { return _state != WatchState::Watching; }))
            {
                if (_clock->now() < _end)
                    continue;
                _state = WatchState::Spent;
                for (auto const& interrupter: _interrupters)
                    interrupter->interrupt();
                return;
            }
        }

        core::IClock const* _clock;
        core::SteadyTimePoint _end;
        std::vector<std::shared_ptr<runtime::Interrupter>> _interrupters;
        mutable std::mutex _mutex;
        std::condition_variable _changed;
        WatchState _state = WatchState::Watching;
        std::thread _thread; ///< Last: it starts once every member it reads is.
    };

    /// Runs every agent of @p agents under the interleaving scheduler of @p seed, within @p guard, its budget
    /// measured on @p budgetClock.
    [[nodiscard]] std::pair<std::vector<AgentObservation>, RunFailure> runInterleaved(
        testing::InterleavingScheduler& scheduler,
        Agents& agents,
        ThreadsGuard const& guard,
        core::IClock const& budgetClock)
    {
        auto calls = std::vector<std::optional<AgentObservation>>(agents.instances.size());
        auto programs = std::vector<testing::AgentProgram> {};
        for (auto const agent: std::views::iota(std::size_t { 0 }, agents.instances.size()))
            programs.push_back(testing::AgentProgram { [&, agent](testing::InterleavingScheduler& running) {
                running.enlist(agents.stores[agent].interrupter());
                calls[agent] = agents.call(agent);
                return testing::AgentObservation {};
            } });
        auto const failure = [&] {
            auto const watch = BudgetWatch { budgetClock, guard.budget, agents };
            auto const run = scheduler.run(programs, guard.deadline);
            if (run)
                return watch.failureOf(RunFailure::None);
            switch (run.error())
            {
                case testing::SchedulerError::Deadlock: return RunFailure::Deadlock;
                case testing::SchedulerError::DeadlineExceeded: return RunFailure::Deadline;
                case testing::SchedulerError::AgentThrew: break;
            }
            return RunFailure::Harness;
        }();
        return settleThreadsRun(calls, failure);
    }

    /// What runOnThreads() observed: its agents' and its failure (settleThreadsRun()), and its wall clock.
    struct ThreadsRun
    {
        std::vector<AgentObservation> agents;  ///< By agent index.
        RunFailure failure = RunFailure::None; ///< Whether the run ended as its programs did.
        std::chrono::nanoseconds wallClock {}; ///< From the agents' release to the last one's end.
    };

    /// Runs every agent of @p agents on a thread of its own, every one started first and then released at
    /// once, as wasmtime-threads-runner does; past @p guard's deadline, or its budget of @p budgetClock,
    /// every store is interrupted.
    [[nodiscard]] ThreadsRun runOnThreads(Agents& agents,
                                          ThreadsGuard const& guard,
                                          core::IClock const& budgetClock)
    {
        auto const count = agents.instances.size();
        auto calls = std::vector<std::optional<AgentObservation>>(count);
        auto mutex = std::mutex {};
        auto changed = std::condition_variable {};
        auto isReleased = false;
        auto ready = std::size_t { 0 };
        auto finished = std::size_t { 0 };
        auto threads = std::vector<std::thread> {};
        threads.reserve(count);
        for (auto const agent: std::views::iota(std::size_t { 0 }, count))
            threads.emplace_back([&, agent] {
                {
                    auto lock = std::unique_lock { mutex };
                    ++ready;
                    changed.notify_all();
                    changed.wait(lock, [&] { return isReleased; });
                }
                calls[agent] = agents.call(agent);
                auto const lock = std::scoped_lock { mutex };
                ++finished;
                changed.notify_all();
            });
        auto failure = RunFailure::None;
        auto wallClock = std::chrono::nanoseconds {};
        {
            auto lock = std::unique_lock { mutex };
            changed.wait(lock, [&] { return ready == count; });
            auto const watch = BudgetWatch { budgetClock, guard.budget, agents };
            auto const start = std::chrono::steady_clock::now();
            isReleased = true;
            changed.notify_all();
            if (!changed.wait_for(lock, guard.deadline, [&] { return finished == count; }))
            {
                failure = RunFailure::Deadline;
                for (auto const& store: agents.stores)
                    store.interrupter()->interrupt();
                changed.wait(lock, [&] { return finished == count; });
            }
            wallClock = std::chrono::steady_clock::now() - start;
            failure = watch.failureOf(failure);
        }
        for (auto& thread: threads)
            thread.join();
        auto [observations, settled] = settleThreadsRun(calls, failure);
        return ThreadsRun { .agents = std::move(observations), .failure = settled, .wallClock = wallClock };
    }

} // namespace

std::vector<ThreadsParticipant> threadsParticipants()
{
    auto participants = std::vector<ThreadsParticipant> {
        { .name = referenceParticipant().name,
          .engine = runtime::ExecutionEngine::Reference,
          .dispatch = api::bestDispatch() },
    };
    for (auto const dispatch: api::availableDispatches())
        participants.push_back({ .name = interpreterParticipant(dispatch).name,
                                 .engine = runtime::ExecutionEngine::Interpreter,
                                 .dispatch = dispatch });
    // The runs go through the api's Engine, which refuses compiled code where the host's float row does not
    // pin the control register (MSVC's arm64): hostRunsCompiledCode(), not the executor's frame rule alone
    // (hasCompiledEngine()), which the scalar lanes drive directly.
    if (!execution::hostRunsCompiledCode())
        return participants;
    for (auto const& set: testing::compiledFeatureSetsOf(execution::HostCpuFeatureProbe {}.features()))
        participants.push_back({ .name = set.name,
                                 .engine = runtime::ExecutionEngine::Compiled,
                                 .dispatch = api::bestDispatch(),
                                 .cpuFeatures = set.features });
    return participants;
}

ThreadsObservation observeThreads(ThreadsParticipant const& participant,
                                  ThreadsProgram const& program,
                                  ThreadsRunConfig const& config)
{
    auto observation = ThreadsObservation {};
    observation.failure = RunFailure::Harness;
    auto const engine = api::Engine { engineConfigOf(participant, config) };
    auto rewritten = std::vector<std::byte> {};
    auto bytes = program.bytes;
    if (participant.rewrite != nullptr)
    {
        auto compiled = text::compileText(participant.rewrite(program.text), text::TextLimits {});
        if (!compiled)
            return observation;
        rewritten = std::move(*compiled);
        bytes = rewritten;
    }
    auto const module = engine.load(bytes);
    if (!module)
        return observation;
    auto memory =
        api::SharedMemory::create(engine,
                                  api::MemoryType { .limits = { .min = 1, .max = ThreadsMaximumPages },
                                                    .sharing = binary::Sharing::Shared });
    if (!memory)
        return observation;
    auto imports = api::Imports {};
    imports.define(std::string { ThreadsMemoryModule }, std::string { ThreadsMemoryName }, *memory);

    auto scheduler = std::optional<testing::InterleavingScheduler> {};
    auto options = api::StoreOptions {};
    if (config.execution == ThreadsExecution::Interleaved)
    {
        scheduler.emplace(config.seed, testing::ScheduleChoice::Seeded, program.agents);
        options.observer = &*scheduler;
        options.waitEnvironment = &*scheduler;
    }
    auto allocator = api::HeapMemoryAllocator {};
    auto agentsCpu = ThreadsCpuClock {};
    auto agents = Agents { .cpu = &agentsCpu };
    if (participant.engine == runtime::ExecutionEngine::Compiled)
        agents.stackBytes += static_cast<std::size_t>(engine.config().nativeStackBytes);
    for ([[maybe_unused]] auto const agent: std::views::iota(0U, program.agents))
    {
        auto& store = agents.stores.emplace_back(engine, allocator, options);
        auto instance = store.instantiate(*module, imports);
        if (!instance)
            return observation;
        agents.instances.push_back(*instance);
    }

    auto const& budgetClock = config.guard.budgetClock != nullptr ? *config.guard.budgetClock : agentsCpu;
    if (config.execution == ThreadsExecution::Interleaved)
        std::tie(observation.agents, observation.failure) =
            runInterleaved(*scheduler, agents, config.guard, budgetClock);
    else
    {
        auto run = runOnThreads(agents, config.guard, budgetClock);
        observation.agents = std::move(run.agents);
        observation.failure = run.failure;
        observation.agentsWallClock = run.wallClock;
    }
    // The program's own memory, where it defines one, shared or not; the host's otherwise.
    auto contents = std::vector<std::byte> {};
    auto const& instance = agents.instances.front();
    if (auto const own = instance.memory(ThreadsMemoryName);
        own && own->sharing() == binary::Sharing::Unshared)
    {
        auto const view = agents.stores.front().memoryView(*own);
        if (view)
            contents.assign(view->begin(), view->end());
        else
            observation.failure = RunFailure::Harness;
    }
    else
    {
        auto const shared = instance.sharedMemory(ThreadsMemoryName).value_or(*memory);
        contents.resize(shared.sizeBytes());
        if (!shared.read(0, contents))
            observation.failure = RunFailure::Harness;
    }
    observation.memoryPages = contents.size() / (uint64_t { 64 } << 10);
    observation.memoryDigest = digestOf(contents);
    return observation;
}

} // namespace isoline::differential
