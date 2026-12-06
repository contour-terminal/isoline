// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <sstream>
#include <string>
#include <vector>

#include "Oracle.hpp"
#include "Script.hpp"
#include "ScriptRunner.hpp"
#include "WastReader.hpp"
#include <isoline/Features.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::FeatureSet;
using isoline::spectest::CommandKind;
using isoline::spectest::NoAgentObserver;
using isoline::spectest::parseOracle;
using isoline::spectest::parseWast;
using isoline::spectest::ScriptOptions;
using isoline::spectest::ScriptRunner;
using isoline::spectest::ThreadSchedule;
using isoline::spectest::Verdict;

namespace
{

/// How many seeds each script runs under: the spec runner's count for the threads suite (D15).
constexpr auto Seeds = uint32_t { 64 };

/// The whole of the file at @p path, which must be readable, read by its size: slurped through an
/// istreambuf_iterator instead, GCC 14's release build reports a potential null dereference of the stream
/// buffer.
[[nodiscard]] std::string contentsOf(std::filesystem::path const& path)
{
    auto file = std::ifstream { path, std::ios::binary };
    REQUIRE(file.good());
    auto text = std::string(std::filesystem::file_size(path), '\0');
    file.read(text.data(), static_cast<std::streamsize>(text.size()));
    REQUIRE(file.gcount() == static_cast<std::streamsize>(text.size()));
    return text;
}

} // namespace

TEST_CASE("SpecThreads.allSeedsPass", "[threading][atomics]")
{
    // Every script of the threads proposal's own suite that starts threads, under every one of the seeds,
    // its threads interleaved by the deterministic scheduler on the reference engine: every command passes,
    // so each litmus `either` set holds under every schedule the seeds give, and none skips (files.txt pins
    // none).
    auto const suite = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests/spec/threads/core/threads";
    auto scripts = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::directory_iterator { suite })
        scripts.push_back(entry.path());
    std::ranges::sort(scripts);
    auto ran = 0;
    for (auto const& directory: scripts)
    {
        auto const name = directory.filename().string();
        auto const commands =
            parseWast(contentsOf(directory / (name + ".wast")), isoline::text::TextLimits {});
        REQUIRE(commands.has_value());
        if (std::ranges::find(*commands, CommandKind::Thread, &isoline::spectest::Command::kind)
            == commands->end())
            continue;
        auto const oracle = parseOracle(contentsOf(directory / (name + ".oracle")));
        REQUIRE(oracle.has_value());
        ++ran;
        for (auto const seed: std::views::iota(uint32_t { 0 }, Seeds))
        {
            auto output = std::ostringstream {};
            auto observer = NoAgentObserver {};
            auto const runner = ScriptRunner { ScriptOptions { .features = FeatureSet::all(),
                                                               .engine = {},
                                                               .schedule = ThreadSchedule::Interleaved,
                                                               .scheduleSeed = seed },
                                               output,
                                               observer };
            auto const verdicts = runner.run(*commands, *oracle, name + ".wast");
            INFO(name << " under seed " << seed << ":\n" << output.str());
            CHECK(std::ranges::count(verdicts, Verdict::Passed) == std::ranges::ssize(verdicts));
        }
    }
    // The litmus files (LB, MP, SB and their atomic forms), the nested ones, and the rest that start threads.
    CHECK(ran == 12);
}
