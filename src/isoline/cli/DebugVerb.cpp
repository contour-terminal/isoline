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
#include <isoline/cli/FileAccess.hpp>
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

    /// Writes what the verb has to say, to the log where the command line names one.
    /// @param context The verb's. @param log `--log`'s file; none: standard error.
    /// @param failure What was wrong; none: nothing was.
    /// @return What the verb exits with.
    [[nodiscard]] ExitCode concluded(VerbContext const& context,
                                     std::optional<std::string> const& log,
                                     std::optional<Failure> const& failure)
    {
        auto const code = failure.has_value() ? exitCodeOf(failure->refusal) : ExitCode::Success;
        if (!log.has_value())
        {
            if (failure.has_value())
                context.diagnostics << failure->message << '\n';
            return code;
        }
        auto const text = std::format(
            "{}\n", failure.has_value() ? failure->message : std::format("{}: the session is over", Subject));
        auto const written = writeOutput(context, *log, std::as_bytes(std::span { text }));
        // The log's own failure is told where a person may still see it, and does not hide the session's.
        return written || failure.has_value() ? code : reported(context, written);
    }

    /// Serves one client, on this thread and two of its own.
    [[nodiscard]] ExitCode serveClient(VerbContext const& context, VerbArguments const& arguments)
    {
        auto const& environment = context.environment;
        auto const& log = arguments.option(VerbOption::Log);
        if (log == StandardStreamPath)
            return reported(
                context,
                fail(
                    Refusal::CommandLine,
                    std::format("{}: error: standard output is the client's; name a file (--log)", Subject)));
        // A log nobody can write is told before a session, and a server that is killed leaves this line.
        if (log.has_value())
        {
            auto const text = std::format("{}: the session has begun\n", Subject);
            if (auto const begun = writeOutput(context, *log, std::as_bytes(std::span { text })); !begun)
                return reported(context, begun);
        }
        if (environment.debugClient == nullptr || environment.loop == nullptr)
            return reported(
                context,
                fail(Refusal::InternalError,
                     std::format("{}: error: internal error: no client or no event loop", Subject)));
        auto const client = environment.debugClient();
        auto launcher = DebugLauncher { context };
        auto clock = dap::SteadyWaitClock {};
        auto session = dap::Session { *client, launcher, clock };
        auto outcome = std::optional<dap::SessionOutcome> {};
        auto const end = runServerJobs(ServerJobs { .read = [&session] { session.read(); },
                                                    .serve = [&session] { session.serve(); },
                                                    .run = [&] { outcome = session.run(); },
                                                    .end = [&client] { client->close(); } });
        auto const code = concluded(context, log, failureOf(end, outcome));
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
