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
#include <utility>
#include <variant>
#include <vector>

#include "DifferentialRunner.hpp"
#include <InterleavingScheduler.hpp>
#include <isoline/Features.hpp>
#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::differential
{

namespace
{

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
        std::deque<api::Store> stores;
        std::vector<api::Instance> instances;
    };

    /// Runs every agent of @p agents under the interleaving scheduler of @p seed.
    [[nodiscard]] std::pair<std::vector<AgentObservation>, RunFailure> runInterleaved(
        testing::InterleavingScheduler& scheduler, Agents& agents, std::chrono::milliseconds deadline)
    {
        auto observations = std::vector<AgentObservation>(agents.instances.size());
        auto programs = std::vector<testing::AgentProgram> {};
        for (auto const agent: std::views::iota(std::size_t { 0 }, agents.instances.size()))
            programs.push_back(testing::AgentProgram { [&, agent](testing::InterleavingScheduler& running) {
                running.enlist(agents.stores[agent].interrupter());
                observations[agent] =
                    callAgent(agents.stores[agent], agents.instances[agent], static_cast<uint32_t>(agent));
                return testing::AgentObservation {};
            } });
        auto const run = scheduler.run(programs, deadline);
        if (run)
            return { std::move(observations), RunFailure::None };
        switch (run.error())
        {
            case testing::SchedulerError::Deadlock: return { std::move(observations), RunFailure::Deadlock };
            case testing::SchedulerError::DeadlineExceeded:
                return { std::move(observations), RunFailure::Deadline };
            case testing::SchedulerError::AgentThrew: break;
        }
        return { std::move(observations), RunFailure::Harness };
    }

    /// Runs every agent of @p agents on a thread of its own, all at once; past @p deadline every store is
    /// interrupted.
    [[nodiscard]] std::pair<std::vector<AgentObservation>, RunFailure> runOnThreads(
        Agents& agents, std::chrono::milliseconds deadline)
    {
        auto const count = agents.instances.size();
        auto observations = std::vector<AgentObservation>(count);
        auto mutex = std::mutex {};
        auto changed = std::condition_variable {};
        auto finished = std::size_t { 0 };
        auto threads = std::vector<std::thread> {};
        threads.reserve(count);
        for (auto const agent: std::views::iota(std::size_t { 0 }, count))
            threads.emplace_back([&, agent] {
                observations[agent] =
                    callAgent(agents.stores[agent], agents.instances[agent], static_cast<uint32_t>(agent));
                auto const lock = std::scoped_lock { mutex };
                ++finished;
                changed.notify_all();
            });
        auto failure = RunFailure::None;
        {
            auto lock = std::unique_lock { mutex };
            if (!changed.wait_for(lock, deadline, [&] { return finished == count; }))
            {
                failure = RunFailure::Deadline;
                for (auto const& store: agents.stores)
                    store.interrupter()->interrupt();
            }
        }
        for (auto& thread: threads)
            thread.join();
        return { std::move(observations), failure };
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
    return participants;
}

ThreadsObservation observeThreads(ThreadsParticipant const& participant,
                                  ThreadsProgram const& program,
                                  ThreadsRunConfig const& config)
{
    auto observation = ThreadsObservation {};
    observation.failure = RunFailure::Harness;
    auto const engine =
        api::Engine { api::EngineConfig { .features = FeatureSet::wasm3().with(Feature::Threads),
                                          .engine = participant.engine,
                                          .dispatch = participant.dispatch,
                                          .mode = config.mode } };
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
    auto agents = Agents {};
    for ([[maybe_unused]] auto const agent: std::views::iota(0U, program.agents))
    {
        auto& store = agents.stores.emplace_back(engine, allocator, options);
        auto instance = store.instantiate(*module, imports);
        if (!instance)
            return observation;
        agents.instances.push_back(*instance);
    }

    auto [agentObservations, failure] = config.execution == ThreadsExecution::Interleaved
                                            ? runInterleaved(*scheduler, agents, config.deadline)
                                            : runOnThreads(agents, config.deadline);
    observation.agents = std::move(agentObservations);
    observation.failure = failure;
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
