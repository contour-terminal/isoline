// SPDX-License-Identifier: Apache-2.0
#include <core/async/Task.hpp>

#include <expected>
#include <format>
#include <utility>

#include <isoline/cli/ComponentRun.hpp>
#include <isoline/cli/GuestDrive.hpp>
#include <isoline/cli/ModuleRun.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/Verbs.hpp>

namespace isoline::cli
{

namespace
{
    /// Drives a module that could be prepared.
    /// @param prepared It, or why it could not.
    /// @return The guest's end, or the failure.
    GuestOutcome driven(std::expected<PreparedModule, Failure> const& prepared)
    {
        return prepared.and_then([](PreparedModule const& module) { return module.drive(nullptr); });
    }

    /// Runs @p arguments' input.
    /// @param context The files, the streams, the CPU probe, the features and the limits.
    /// @param arguments The input, the engine, the export and its arguments.
    /// @return The guest's end, or the failure.
    core::async::Task<GuestOutcome> run(VerbContext context, VerbArguments arguments)
    {
        auto const& input = arguments.input;
        auto const cacheOptions = toolCacheOptionsFrom(arguments);
        if (!cacheOptions)
            co_return fail(Refusal::CommandLine, std::format("{}: error: {}", input, cacheOptions.error()));
        auto const maxBytes = readLimitOf(input, context);
        auto read = inputOf(co_await context.files.read(input, maxBytes), input, maxBytes);
        if (!read)
            co_return std::unexpected { std::move(read).error() };
        if (isObject(*read))
            co_return driven(co_await prepareObject(context, std::move(arguments), std::move(*read)));
        auto bytes = binaryOf(std::move(*read), context, input);
        if (!bytes)
            co_return std::unexpected { bytes.error() };
        if (formatOf(*bytes).kind == BinaryKind::Component)
            co_return co_await runComponent(context, std::move(arguments), std::move(*bytes));
        co_return driven(
            co_await prepareModule(context, std::move(arguments), *cacheOptions, std::move(*bytes)));
    }

    /// Runs the input, and says what the guest exits with.
    /// @param status Set to that where it did not fail; borrowed.
    /// @return Nothing, or the failure.
    Work runToStatus(VerbContext context, VerbArguments arguments, ExitCode* status)
    {
        auto const outcome = co_await run(context, std::move(arguments));
        if (!outcome)
            co_return std::unexpected { outcome.error() };
        *status = outcome->status;
        co_return std::expected<void, Failure> {};
    }
} // namespace

core::async::Task<ExitCode> runVerb(VerbContext context, VerbArguments arguments)
{
    auto subject = arguments.input;
    auto status = ExitCode::Success;
    auto const outcome =
        co_await guarded(runToStatus(context, std::move(arguments), &status), std::move(subject));
    // A component's own exit status passes through unchanged, whatever its value (P14a D10).
    if (outcome)
        co_return status;
    co_return reported(context, outcome);
}

} // namespace isoline::cli
