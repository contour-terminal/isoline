// SPDX-License-Identifier: Apache-2.0
// What a wasi:cli/command run ends in (P14a D10), as the CLI and the C API read it: the exit status of
// `run`'s result, an exit the guest asked for, a trap, a host failure.
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>

#include <isoline/component/api/CallError.hpp>
#include <isoline/wasi/CommandRun.hpp>
#include <isoline/wasi/WasiContext.hpp>

using isoline::component::api::ComponentCallError;
using isoline::component::api::ComponentCallFailure;
using isoline::wasi::CommandEnd;
using isoline::wasi::CommandOutcome;
using isoline::wasi::ExitRequest;
using isoline::wasi::failedCommandOutcome;
using isoline::wasi::returnedCommandOutcome;

TEST_CASE("CommandRun.resultCaseIsTheExitStatus")
{
    // `ok` is 0, `err` is 1, and a case past them (none in WIT) is 1 too.
    CHECK(returnedCommandOutcome(0) == CommandOutcome { .end = CommandEnd::Returned, .exitCode = 0 });
    CHECK(returnedCommandOutcome(1) == CommandOutcome { .end = CommandEnd::Returned, .exitCode = 1 });
    CHECK(returnedCommandOutcome(7) == CommandOutcome { .end = CommandEnd::Returned, .exitCode = 1 });
}

TEST_CASE("CommandRun.exitAskedForWinsOverTheFailure")
{
    auto const trapped = ComponentCallError { .failure = ComponentCallFailure::Trap, .detail = {} };
    auto const outcome = failedCommandOutcome(trapped, ExitRequest { .code = 3 });
    CHECK(outcome.end == CommandEnd::ExitRequested);
    CHECK(outcome.exitCode == 3);
    CHECK_FALSE(outcome.failure.has_value());
}

TEST_CASE("CommandRun.trapsAndInterruptsAreTrapped")
{
    for (auto const failure: { ComponentCallFailure::Trap, ComponentCallFailure::Interrupted })
    {
        auto const error = ComponentCallError { .failure = failure, .detail = {} };
        auto const outcome = failedCommandOutcome(error, std::nullopt);
        CHECK(outcome.end == CommandEnd::Trapped);
        CHECK(outcome.failure == error);
    }
}

TEST_CASE("CommandRun.anyOtherFailureIsTheHosts")
{
    auto const error = ComponentCallError { .failure = ComponentCallFailure::HostFailure, .detail = {} };
    auto const outcome = failedCommandOutcome(error, std::nullopt);
    CHECK(outcome.end == CommandEnd::HostFailure);
    CHECK(outcome.failure == error);
}
