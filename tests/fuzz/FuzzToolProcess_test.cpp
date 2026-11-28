// SPDX-License-Identifier: Apache-2.0
// The five fuzz tools as a person runs them: their executables, built beside this test, with -h, with an
// option they do not know.
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "FuzzTools.hpp"
#include <ProcessRunner.hpp>
#include <testing/ScratchDirectory.hpp>

using namespace isoline::fuzz;

namespace
{

/// The build the fuzz targets are linked in, which CMake states.
constexpr auto ThisBuild = ISOLINE_FUZZ_LIBFUZZER != 0 ? FuzzBuild::LibFuzzer : FuzzBuild::Replay;

/// Long enough for any tool that ends on its own, under a sanitizer or an emulator.
constexpr auto Generous = std::chrono::milliseconds { 60'000 };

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
                && (ThisBuild == FuzzBuild::Replay || row.kind == FuzzToolKind::Writer))
            {
                CHECK(result->exitCode == 0);
                continue;
            }
            CHECK(result->exitCode == ExitUsage);
            CHECK(result->standardError.contains(option));
            CHECK_FALSE(result->standardError.contains("cannot read"));
        }
}
