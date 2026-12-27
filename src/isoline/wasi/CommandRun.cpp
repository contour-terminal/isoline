// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/CommandRun.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

#include <isoline/component/api/Typed.hpp>
#include <isoline/wasi/LoopTurn.hpp>
#include <isoline/wasi/generated/BoundFunctions.hpp>

namespace isoline::wasi
{

namespace
{
    namespace componentApi = component::api;

    /// The run export as the bound-function table spells it, which the call log records.
    constexpr auto RunExportPath = std::string_view { "wasi:cli/run#run" };

    /// What `run`'s result case exits with (D10): one row per case of `result`.
    struct RunResultRow
    {
        uint32_t caseIndex; ///< The case of `result` the guest returned.
        uint8_t status;     ///< The process's exit status.
    };

    /// `ok` is 0, `err` is 1.
    constexpr auto RunResultRows = std::to_array<RunResultRow>({
        { .caseIndex = 0, .status = 0 },
        { .caseIndex = 1, .status = 1 },
    });

    /// The exit status of a result case no row names.
    constexpr auto OtherCaseStatus = uint8_t { 1 };

    /// The longest the drive waits on the loop between two turns of a store that awaits the host.
    constexpr auto MaxHostWait = std::chrono::microseconds { 1000 };

    /// The first wait after a store found nothing ready; each further one doubles, up to MaxHostWait.
    constexpr auto FirstHostWait = std::chrono::microseconds { 16 };

    /// How many threads the store resumes in a row before the loop gets a turn.
    constexpr auto RunsPerLoopTurn = 64;
} // namespace

core::async::Task<DriveEnd> driveCall(core::net::EventLoop* loop,
                                      componentApi::ComponentStore* store,
                                      componentApi::PendingCall const* call,
                                      IDriveHook* turns)
{
    auto wait = std::chrono::microseconds { 0 };
    auto runs = 0;
    while (call->state() == componentApi::PendingState::Running)
    {
        if (askBetweenTurns(turns) == Turn::End)
            co_return DriveEnd { .state = DriveState::Stopped };
        auto const ticked = store->tick();
        if (!ticked)
            co_return DriveEnd { .state = DriveState::Failed, .failure = ticked.error() };
        switch (*ticked)
        {
            case componentApi::TickResult::Ran:
                wait = std::chrono::microseconds { 0 };
                if (++runs < RunsPerLoopTurn)
                    continue;
                runs = 0;
                co_await turnOf(loop);
                continue;
            case componentApi::TickResult::AwaitingHost:
                co_await loop->delay(wait);
                wait = std::min(std::max(wait * 2, FirstHostWait), MaxHostWait);
                continue;
            case componentApi::TickResult::Idle: co_return DriveEnd { .state = DriveState::Stuck };
        }
    }
    co_return DriveEnd {};
}

void recordRunExport(ICallRecorder* recorder)
{
    if (recorder == nullptr)
        return;
    auto const functions = generated::boundFunctions();
    auto const found =
        std::ranges::find_if(functions, [](componentApi::typed::BoundFunction const& function) {
            return function.path == RunExportPath
                   && function.direction == componentApi::typed::BindingDirection::Export;
        });
    if (found != functions.end())
        recorder->reached(*found);
}

CommandOutcome returnedCommandOutcome(uint32_t caseIndex) noexcept
{
    auto const row = std::ranges::find(RunResultRows, caseIndex, &RunResultRow::caseIndex);
    return CommandOutcome { .end = CommandEnd::Returned,
                            .exitCode = row == RunResultRows.end() ? OtherCaseStatus : row->status };
}

CommandOutcome failedCommandOutcome(componentApi::ComponentCallError const& error,
                                    std::optional<ExitRequest> exit)
{
    if (exit)
        return CommandOutcome { .end = CommandEnd::ExitRequested, .exitCode = exit->code };
    using enum componentApi::ComponentCallFailure;
    if (error.failure == Trap || error.failure == Interrupted)
        return CommandOutcome { .end = CommandEnd::Trapped, .failure = error };
    // A host function's failure, or a refusal of the call itself.
    return CommandOutcome { .end = CommandEnd::HostFailure, .failure = error };
}

CommandOutcome commandOutcomeOf(DriveEnd const& end,
                                componentApi::PendingCall& call,
                                std::optional<ExitRequest> exit)
{
    switch (end.state)
    {
        case DriveState::Failed:
            return failedCommandOutcome(end.failure.value_or(componentApi::ComponentCallError {}), exit);
        case DriveState::Stuck: return CommandOutcome { .end = CommandEnd::Stuck };
        case DriveState::Stopped: return CommandOutcome { .end = CommandEnd::Stopped };
        case DriveState::Resolved: break;
    }
    if (call.state() != componentApi::PendingState::Returned)
        // uncovered-begin(resolved-unreturned)
        return failedCommandOutcome(componentApi::ComponentCallError {}, exit);
    // uncovered-end(resolved-unreturned)
    if (auto results = call.takeResults(); results && results->rootCount() == 1)
        return returnedCommandOutcome(results->root(0).caseIndex());
    // wasi:cli/exit ends the call (RunComponent.noResult): a `run` that asked to exit does not return.
    if (exit)
        // uncovered-begin(exit-then-returned)
        return CommandOutcome { .end = CommandEnd::ExitRequested, .exitCode = exit->code };
    // uncovered-end(exit-then-returned)
    return CommandOutcome { .end = CommandEnd::NoResult };
}

} // namespace isoline::wasi
