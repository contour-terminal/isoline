// SPDX-License-Identifier: Apache-2.0
#include <core/async/Task.hpp>

#include <exception>
#include <expected>
#include <format>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/cli/DebugLauncher.hpp>
#include <isoline/cli/DebugLog.hpp>
#include <isoline/cli/ServerThreads.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/dap/Session.hpp>
#include <isoline/dap/SessionEnd.hpp>
#include <isoline/dap/WaitClock.hpp>

namespace isoline::cli
{

namespace
{
    /// What the verb's own messages begin with.
    constexpr auto Subject = std::string_view { "isoline debug" };

    /// What was wrong with a session.
    /// @param end How its threads ended. @param outcome How it ended; nothing where a job threw first.
    /// @return It; nothing where the client went as clients do.
    [[nodiscard]] std::optional<Failure> failureOf(ServerJobsEnd const& end,
                                                   std::optional<dap::SessionOutcome> const& outcome)
    {
        if (end.failure != nullptr)
        {
            try
            {
                std::rethrow_exception(end.failure);
            }
            catch (...)
            {
                return failureOfCurrentException(Subject);
            }
        }
        if (!outcome.has_value() || outcome->end != dap::SessionEnd::StreamFailed)
            return std::nullopt;
        return Failure { .refusal = Refusal::Unreadable,
                         .message =
                             std::format("{}: error: {}",
                                         Subject,
                                         outcome->reason.empty() ? "the client's stream failed"
                                                                 : std::string_view { outcome->reason }) };
    }

    /// Writes what the verb has to say, to the log where there is one.
    /// @param context The verb's. @param log The log; null: standard error.
    /// @param failure What was wrong; none: nothing was.
    /// @return What the verb exits with.
    [[nodiscard]] ExitCode concluded(VerbContext const& context,
                                     DebugLog* log,
                                     std::optional<Failure> const& failure)
    {
        auto const code = failure.has_value() ? exitCodeOf(failure->refusal) : ExitCode::Success;
        auto const written =
            log == nullptr
                ? std::expected<void, Failure> {}
                : log->conclude(failure.has_value() ? failure->message
                                                    : std::format("{}: the session is over", Subject));
        // The log's own failure is told where a person may still see it, and does not hide the session's.
        if (failure.has_value() && (log == nullptr || !written))
            context.diagnostics << failure->message << '\n';
        return failure.has_value() ? code : reported(context, written);
    }

    /// Serves one client, on this thread and two of its own.
    [[nodiscard]] ExitCode serveClient(VerbContext const& context, VerbArguments const& arguments)
    {
        auto const& environment = context.environment;
        if (environment.debugClient == nullptr || environment.loop == nullptr)
            return reported(
                context,
                fail(Refusal::InternalError,
                     std::format("{}: error: internal error: no client or no event loop", Subject)));
        auto log = std::optional<DebugLog> {};
        if (auto const& path = arguments.option(VerbOption::Log); path.has_value())
        {
            auto opened = DebugLog::open(context, *path);
            if (!opened)
                return reported(context, std::unexpected { std::move(opened).error() });
            log.emplace(*std::move(opened));
        }
        auto* const logOrNone = log.has_value() ? &*log : nullptr;
        auto const client = environment.debugClient();
        auto launcher = DebugLauncher { context, logOrNone };
        auto clock = dap::SteadyWaitClock {};
        auto session = dap::Session { *client, launcher, clock };
        auto outcome = std::optional<dap::SessionOutcome> {};
        auto const end = runServerJobs(ServerJobs { .read = [&session] { session.read(); },
                                                    .serve = [&session] { session.serve(); },
                                                    .run = [&] { outcome = session.run(); },
                                                    .end = [&client] { client->close(); } });
        auto const code = concluded(context, logOrNone, failureOf(end, outcome));
        // Before anything here is destroyed: a stuck thread still uses the client and the session.
        if (end.threads == ServerThreadsEnd::Stuck)
            endProcessAtOnce(context, code); // uncovered(stuck-client)
        return code;
    }
} // namespace

core::async::Task<ExitCode> debugVerb(VerbContext context, VerbArguments arguments)
{
    // One plain call: the program is loaded and driven by a loop within this turn of the verb's.
    co_return serveClient(context, arguments);
}

} // namespace isoline::cli
