// SPDX-License-Identifier: Apache-2.0
// The main of a fuzz target in a build without libFuzzer (every build but the clang-fuzz presets): it runs
// the target (FuzzerEntry.hpp) on each file its command line names, and on every file of each directory it
// names, in name order, as libFuzzer runs a corpus. Its command line is the target's FuzzTools row: -h and
// --help print its usage, and an option it does not know is refused, never read as an input. Exits with 0
// when every input passed, ExitFinding at the first finding, ExitUsage on a command line or file error.
// Ctrl+C stops it at once, as any process: it holds nothing that outlives it.
#include <core/platform/NativeFileSystem.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <print>
#include <span>
#include <string>
#include <vector>

#include "FuzzTools.hpp"
#include "FuzzerEntry.hpp"

namespace
{

constexpr auto ExitPassed = 0;

/// The inputs @p path names: itself, or a directory's files in name order.
[[nodiscard]] std::vector<std::filesystem::path> inputsOf(std::filesystem::path const& path)
{
    if (!std::filesystem::is_directory(path))
        return { path };
    auto files = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::directory_iterator { path })
        if (entry.is_regular_file())
            files.push_back(entry.path());
    std::ranges::sort(files);
    return files;
}

} // namespace

int main(int argc, char* argv[])
{
    auto const& entry = isoline::fuzz::thisFuzzer;
    auto const name = isoline::fuzz::fuzzToolRow(entry.tool).name;
    auto const arguments = isoline::fuzz::argumentsOf(argc, argv);
    // A fuzz-table row's flags (FuzzRowOptions.hpp), so that a finding replays as its row ran it; the rest is
    // the tool's command line.
    auto const split = isoline::fuzz::splitRowFlags(arguments);
    auto const operands = isoline::fuzz::parseToolCommandLine(entry.tool, split.rest);
    if (!operands)
        return isoline::fuzz::reportEarlyExit(operands.error());
    if (auto const used = isoline::fuzz::checkRowFlagUse(entry, split.rowFlags); !used)
        return isoline::fuzz::reportEarlyExit(isoline::fuzz::commandLineRefusal(entry.tool, used.error()));
    if (auto const ready = entry.initialize(split.rowFlags); !ready)
    {
        std::println(stderr, "{}: {}", name, ready.error());
        return isoline::fuzz::ExitUsage;
    }
    auto inputs = 0;
    for (auto const& operand: *operands)
    {
        for (auto const& path: inputsOf(operand))
        {
            auto const bytes = core::platform::NativeFileSystem::instance().readFile(path);
            if (!bytes)
            {
                std::println(stderr, "{}: cannot read '{}'", name, path.string());
                return isoline::fuzz::ExitUsage;
            }
            if (auto const finding = entry.run(std::as_bytes(std::span { *bytes })); !finding)
            {
                std::print(stderr, "{}", finding.error());
                std::println(stderr, "{}: the finding is '{}'", name, path.string());
                return isoline::fuzz::ExitFinding;
            }
            ++inputs;
        }
    }
    std::println("{}: {} inputs replayed, none a finding", name, inputs);
    return ExitPassed;
}
