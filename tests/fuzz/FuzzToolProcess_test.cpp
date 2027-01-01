// SPDX-License-Identifier: Apache-2.0
// The fuzz tools as a person runs them: their executables, built beside this test, with -h, with an
// option they do not know, and stopped with SIGINT (a terminal's Ctrl+C) and SIGTERM.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "FuzzTools.hpp"
#include "testing/StopProbe.hpp"
#include <ProcessRunner.hpp>
#include <testing/ScratchDirectory.hpp>

using namespace isoline::fuzz;

namespace
{

/// The build the fuzz targets are linked in, which CMake states.
constexpr auto ThisBuild = ISOLINE_FUZZ_LIBFUZZER != 0 ? FuzzBuild::LibFuzzer : FuzzBuild::Replay;

/// ThisBuild, as a condition beside a run-time one reads it: through a call, so that the condition is no
/// constant expression, which MSVC reports (C4127) where it is one, alone or within || and &&.
[[nodiscard]] FuzzBuild thisBuild() noexcept
{
    return ThisBuild;
}

/// Long enough for any tool that ends on its own, under a sanitizer or an emulator.
constexpr auto Generous = std::chrono::milliseconds { 60'000 };

/// How long a tool may take to stop once asked: the owner's bound.
constexpr auto StopDeadline = std::chrono::milliseconds { 5'000 };

/// libFuzzer's -interrupted_exit_code by default.
constexpr auto LibFuzzerInterrupted = 72;

/// The executable of @p row, built beside this test.
[[nodiscard]] std::filesystem::path executableOf(FuzzToolRow const& row)
{
    return std::filesystem::path { ISOLINE_FUZZ_TOOL_DIRECTORY }
           / std::format("{}{}", row.name, ISOLINE_EXECUTABLE_SUFFIX);
}

/// A directory of this test's own, which no other run shares.
[[nodiscard]] std::filesystem::path scratchPath(std::string_view name)
{
    return std::filesystem::current_path() / std::format("fuzz-tool-process-{}", name);
}

/// The committed inputs of a fuzz target. Unused where the targets link libFuzzer, whose busy command line
/// (busyCommandLine()) runs from a corpus instead.
[[nodiscard, maybe_unused]] std::filesystem::path inputsOf(FuzzToolRow const& row)
{
    return std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests/fuzz/regressions" / row.inputs;
}

/// Makes @p path a named pipe, which blocks whoever opens it until the stop; skips the case where none can
/// be.
void makeBlocking(std::filesystem::path const& path)
{
    if (auto const made = testing::makeBlockingInput(path); !made)
    {
        if (made.error().kind == testing::StopProbeErrorKind::Unsupported)
            SKIP(made.error().detail);
        FAIL(made.error().detail);
    }
}

/// A command line on which @p row runs until it is asked to stop, its files in @p scratch.
[[nodiscard]] std::vector<std::string> busyCommandLine(FuzzToolRow const& row,
                                                       std::filesystem::path const& scratch)
{
    switch (row.tool)
    {
        case FuzzTool::ModuleWriter:
            // An input that blocks its reader, as a read of a terminal or a pipe would.
            makeBlocking(scratch / "input");
            return { (scratch / "input").string(), scratch.string() };
        case FuzzTool::SeedWriter:
            // A first seed file that blocks its writer.
            std::filesystem::create_directories(scratch / "seeds");
            makeBlocking(scratch / "seeds" / "hostile-0.wasm");
            return { "load", (scratch / "seeds").string(), "262144" };
        case FuzzTool::DifferentialFuzzer:
        case FuzzTool::DifferentialLinkedFuzzer:
        case FuzzTool::LoadFuzzer:
        case FuzzTool::TextFuzzer:
        case FuzzTool::CompileFuzzer:
        case FuzzTool::DisassemblerFuzzer:
        case FuzzTool::ThreadsFuzzer:
        case FuzzTool::GarbageCollectionOracleFuzzer: break;
        case FuzzTool::CApiSequenceFuzzer: break;
    }
    if constexpr (ThisBuild == FuzzBuild::LibFuzzer)
    {
        std::filesystem::create_directories(scratch / "corpus");
        return { "-print_final_stats=1",
                 std::format("-max_len={}", row.maxLength),
                 std::format("-artifact_prefix={}/", scratch.string()),
                 (scratch / "corpus").string() };
    }
    else
    {
        makeBlocking(scratch / "blocking-input");
        return { inputsOf(row).string(), (scratch / "blocking-input").string() };
    }
}

/// How many times a tool is asked to stop by each request, each a little later into its run: a stop can land
/// anywhere in libFuzzer's loop, which the deterministic probe case does not reach.
[[nodiscard]] int roundsOf(FuzzToolRow const& row)
{
    if (thisBuild() == FuzzBuild::Replay || row.kind == FuzzToolKind::Writer)
        return 1;
    return row.tool == FuzzTool::DifferentialFuzzer || row.tool == FuzzTool::DifferentialLinkedFuzzer ? 8 : 2;
}

/// How long a tool runs before it is asked to stop in round @p round.
[[nodiscard]] std::chrono::milliseconds delayOf(FuzzToolRow const& row, int round)
{
    if (row.kind == FuzzToolKind::Writer || thisBuild() == FuzzBuild::Replay)
        return std::chrono::milliseconds { 300 };
    return std::chrono::milliseconds { 300 + (round * 131) };
}

/// The signal @p request sends.
[[nodiscard]] int signalOf(testing::StopRequest request)
{
    return request == testing::StopRequest::Interrupt ? SIGINT : SIGTERM;
}

/// The name of the signal @p request sends.
[[nodiscard]] std::string_view signalName(testing::StopRequest request)
{
    return request == testing::StopRequest::Interrupt ? "SIGINT" : "SIGTERM";
}

/// Both ways a tool is asked to stop.
constexpr auto StopRequests =
    std::to_array({ testing::StopRequest::Interrupt, testing::StopRequest::Terminate });

} // namespace

TEST_CASE("FuzzToolProcess.helpPrintsTheUsage")
{
    auto const scratch = isoline::differential::testing::ScratchDirectory { scratchPath("help") };
    auto runner = isoline::differential::ProcessRunner { scratch.path() };
    for (auto const& row: FuzzTools)
        for (auto const spelling: { "-h", "--help" })
        {
            INFO(row.name << ' ' << spelling);
            auto const result =
                runner.run(executableOf(row), std::vector<std::string> { spelling }, Generous);
            REQUIRE(result.has_value());
            CHECK(result->exitCode == 0);
            auto output = result->standardOutput;
            std::erase(output, '\r');
            CHECK(output == toolHelp(row.tool, ThisBuild));
        }
}

TEST_CASE("FuzzToolProcess.anUnknownOptionExitsWithTwo")
{
    // Before, libFuzzer fuzzed the working directory, and the replay main tried to read the option as a file.
    auto const scratch = isoline::differential::testing::ScratchDirectory { scratchPath("unknown") };
    auto runner = isoline::differential::ProcessRunner { scratch.path() };
    for (auto const& row: FuzzTools)
        for (auto const option: { "--no-such-option", "-nope", "-help" })
        {
            INFO(row.name << ' ' << option);
            auto const result = runner.run(executableOf(row), std::vector<std::string> { option }, Generous);
            REQUIRE(result.has_value());
            // ::core::cli, which reads the command line outside libFuzzer, takes `-help` for `--help`. Under
            // libFuzzer every flag is `-name=value`, and libFuzzer would warn about `-help` and start a run.
            if (option == std::string_view { "-help" }
                && (thisBuild() == FuzzBuild::Replay || row.kind == FuzzToolKind::Writer))
            {
                CHECK(result->exitCode == 0);
                continue;
            }
            CHECK(result->exitCode == ExitUsage);
            CHECK(result->standardError.contains(option));
            CHECK_FALSE(result->standardError.contains("cannot read"));
        }
}

TEST_CASE("FuzzToolProcess.aStopEndsEveryTool")
{
    for (auto const& row: FuzzTools)
        for (auto const request: StopRequests)
            for (auto const round: std::views::iota(0, roundsOf(row)))
            {
                auto const scratch = isoline::differential::testing::ScratchDirectory { scratchPath(
                    std::format("stop-{}", row.name)) };
                auto const arguments = busyCommandLine(row, scratch.path());
                auto const delay = delayOf(row, round);
                auto const result = testing::stopAfter(
                    executableOf(row), arguments, scratch.path() / "output", request, delay, StopDeadline);
                if (!result && result.error().kind == testing::StopProbeErrorKind::Unsupported)
                    SKIP(result.error().detail);
                REQUIRE(result.has_value());
                INFO(row.name << ", " << signalName(request) << ", round " << round << ", asked after "
                              << delay.count() << " ms, stopped "
                              << (result->afterRequest ? result->afterRequest->count() : -1)
                              << " us later (-1: before the request):\n"
                              << result->output);
                // It ran until asked, and stopped within the deadline.
                REQUIRE(result->end != testing::StopEnd::StillRunning);
                REQUIRE(result->afterRequest.has_value());
                CHECK(*result->afterRequest < StopDeadline);
                if (thisBuild() == FuzzBuild::LibFuzzer && row.kind == FuzzToolKind::Fuzzer)
                {
                    // libFuzzer's own way out: its exit status, and its final statistics.
                    CHECK(result->end == testing::StopEnd::Exited);
                    CHECK(result->status == LibFuzzerInterrupted);
                    CHECK(result->output.contains("run interrupted"));
                    CHECK(result->output.contains("stat::number_of_executed_units"));
                }
                else
                {
                    // The replay main and the writers keep the default action: the signal ends them.
                    CHECK(result->end == testing::StopEnd::Signalled);
                    CHECK(result->status == signalOf(request));
                }
            }
}

TEST_CASE("FuzzToolProcess.aStopInsideAnInputWaitsForItsEnd")
{
    // The stop probe raises the signal its input names from inside the input, every time: libFuzzer's own
    // handler would run there, at whatever the input was doing, and hung when that was an allocation.
    if (thisBuild() != FuzzBuild::LibFuzzer)
        SKIP("the stop probe is a libFuzzer target: it is built in the clang-fuzz presets alone");
    auto const probe = std::filesystem::path { ISOLINE_FUZZ_TOOL_DIRECTORY }
                       / std::format("isoline_fuzz_stop_probe{}", ISOLINE_EXECUTABLE_SUFFIX);
    for (auto const request: StopRequests)
    {
        auto const scratch = isoline::differential::testing::ScratchDirectory { scratchPath("stop-probe") };
        std::filesystem::create_directories(scratch.path() / "corpus");
        auto input = std::ofstream { scratch.path() / "corpus" / "stop", std::ios::binary };
        input << signalName(request);
        input.close();
        auto const arguments =
            std::vector<std::string> { "-print_final_stats=1", (scratch.path() / "corpus").string() };
        // The probe stops itself: no request comes within the delay.
        auto const result =
            testing::stopAfter(probe, arguments, scratch.path() / "output", request, Generous, StopDeadline);
        REQUIRE(result.has_value());
        INFO(signalName(request) << ":\n" << result->output);
        CHECK(result->end == testing::StopEnd::Exited);
        CHECK(result->status == LibFuzzerInterrupted);
        auto const& output = result->output;
        auto const marker = output.find(std::format("raised {}; the input ends now", signalName(request)));
        auto const interrupted = output.find("libFuzzer: run interrupted; exiting");
        auto const statistics = output.find("stat::number_of_executed_units");
        REQUIRE(marker != std::string::npos);
        REQUIRE(interrupted != std::string::npos);
        REQUIRE(statistics != std::string::npos);
        CHECK(marker < interrupted);
        CHECK(interrupted < statistics);
    }
}
