// SPDX-License-Identifier: Apache-2.0
// The main of a component fuzz target in a build without libFuzzer (every build but the clang-fuzz
// presets): it runs the target (ComponentFuzzTargets.hpp) on each file its command line names, and on every
// file of each directory it names and its subdirectories, in name order, as libFuzzer reads a corpus. So
// clang-tidy checks the targets, and the unit run replays the seeds and regressions through them. Exits 0
// when every input passed, ExitFinding at the first finding, ExitUsage when a file cannot be read.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <print>
#include <span>
#include <string_view>
#include <vector>

#include "ComponentFuzzTargets.hpp"

namespace
{

/// The inputs @p path names: itself, or the files of a directory and its subdirectories in name order, as
/// libFuzzer reads a corpus directory.
[[nodiscard]] std::vector<std::filesystem::path> inputsOf(std::filesystem::path const& path)
{
    if (!std::filesystem::is_directory(path))
        return { path };
    auto files = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::recursive_directory_iterator { path })
        if (entry.is_regular_file())
            files.push_back(entry.path());
    std::ranges::sort(files);
    return files;
}

} // namespace

int main(int argc, char* argv[])
{
    auto const& target = isoline::fuzz::component::thisTarget;
    auto const operands = std::span { argv, static_cast<std::size_t>(argc) }.subspan(1);
    auto inputs = 0;
    for (auto const* operand: operands)
    {
        for (auto const& path: inputsOf(operand))
        {
            auto file = std::ifstream { path, std::ios::binary };
            if (!file)
            {
                std::println(stderr, "{}: cannot read '{}'", target.name, path.string());
                return isoline::fuzz::component::ExitUsage;
            }
            auto const bytes = std::vector<char> { std::istreambuf_iterator<char> { file }, {} };
            if (auto const finding = target.run(std::as_bytes(std::span { bytes })); !finding)
            {
                std::println(stderr, "{}: FINDING: {}", target.name, finding.error());
                std::println(stderr, "{}: the finding is '{}'", target.name, path.string());
                return isoline::fuzz::component::ExitFinding;
            }
            ++inputs;
        }
    }
    std::println("{}: {} inputs replayed, none a finding", target.name, inputs);
    return 0;
}
