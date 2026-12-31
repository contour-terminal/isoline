// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include "FuzzTools.hpp"

using namespace isoline::fuzz;

namespace
{

/// Parses @p tokens as @p tool's command line outside libFuzzer.
[[nodiscard]] auto parse(FuzzTool tool, std::vector<std::string_view> const& tokens)
{
    return parseToolCommandLine(tool, tokens);
}

/// Screens @p tokens as @p tool's command line under libFuzzer.
[[nodiscard]] auto screen(FuzzTool tool, std::vector<std::string_view> const& tokens)
{
    return screenLibFuzzerCommandLine(tool, tokens);
}

} // namespace

TEST_CASE("FuzzTools.helpIsEveryToolsUsage")
{
    for (auto const& row: FuzzTools)
    {
        for (auto const build: { FuzzBuild::Replay, FuzzBuild::LibFuzzer })
        {
            auto const text = toolHelp(row.tool, build);
            INFO(row.name << ":\n" << text);
            CHECK(text.contains(row.name));
            for (auto const& option: FuzzToolOptions)
                CHECK(text.contains(std::string { "--" } + std::string { option.name }));
            CHECK(text.contains("docs/fuzzing.md"));
            // libFuzzer's usage names its own operands (CORPUS, FILE) in place of the replay main's.
            if (row.kind == FuzzToolKind::Writer || build == FuzzBuild::Replay)
                for (auto const& operand: row.operands)
                    CHECK(text.contains(operand.placeholder));
            if (row.kind != FuzzToolKind::Fuzzer)
                continue;
            CHECK(text.contains(std::string { "tests/fuzz/regressions/" } + std::string { row.inputs }));
            if (build == FuzzBuild::LibFuzzer)
            {
                CHECK(text.contains("-help=1"));
                CHECK(text.contains("-max_len=" + std::to_string(row.maxLength)));
                CHECK(text.contains("-timeout=" + std::to_string(row.libFuzzerTimeout.count())));
                CHECK(text.contains("22:00"));
                CHECK(text.contains("Ctrl+C"));
            }
            else
                CHECK(text.contains("clang-fuzz"));
        }
    }
}

TEST_CASE("FuzzTools.helpOptionStopsWithTheUsage")
{
    for (auto const& row: FuzzTools)
        for (auto const spelling: { "-h", "--help" })
        {
            INFO(row.name << ' ' << spelling);
            auto const parsed = parse(row.tool, { spelling });
            REQUIRE_FALSE(parsed.has_value());
            CHECK(parsed.error().kind == EarlyExitKind::Help);
            CHECK(parsed.error().text == toolHelp(row.tool, FuzzBuild::Replay));
            auto const screened = screen(row.tool, { "-max_len=64", spelling });
            REQUIRE_FALSE(screened.has_value());
            CHECK(screened.error().kind == EarlyExitKind::Help);
            CHECK(screened.error().text == toolHelp(row.tool, FuzzBuild::LibFuzzer));
        }
}

TEST_CASE("FuzzTools.anOptionIsNeverAnInput")
{
    // The replay main took `--help` for a file, and refused it as one it could not read.
    for (auto const& row: FuzzTools)
    {
        INFO(row.name);
        for (auto const& tokens: std::vector<std::vector<std::string_view>> {
                 { "--no-such-option" }, { "-x" }, { "a", "b", "c", "--no-such-option" } })
        {
            auto const parsed = parse(row.tool, tokens);
            REQUIRE_FALSE(parsed.has_value());
            CHECK(parsed.error().kind == EarlyExitKind::CommandLine);
            CHECK(parsed.error().text.starts_with(row.name));
            CHECK_FALSE(parsed.error().text.contains("cannot read"));
        }
        // After an operand, -h is still the option.
        auto const late = parse(row.tool, { "a", "b", "c", "--help" });
        REQUIRE_FALSE(late.has_value());
        CHECK(late.error().kind == EarlyExitKind::Help);
    }
}

TEST_CASE("FuzzTools.libFuzzerRefusesTheOptionsItWouldIgnore")
{
    // libFuzzer ignores every `--` token, so `--help` started a run in the working directory.
    auto const refused = screen(FuzzTool::DifferentialFuzzer, { "-runs=10", "--no-such-option", "corpus" });
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().kind == EarlyExitKind::CommandLine);
    CHECK(refused.error().text.contains("--no-such-option"));
    // libFuzzer warns about a one-dash token that is not `-name=value` and starts a run anyway.
    for (auto const token: { "-help", "-nope", "-x" })
    {
        INFO(token);
        auto const oneDash = screen(FuzzTool::LoadFuzzer, { token });
        REQUIRE_FALSE(oneDash.has_value());
        CHECK(oneDash.error().kind == EarlyExitKind::CommandLine);
        CHECK(oneDash.error().text.contains(token));
    }
    // OSS-Fuzz's run_fuzzer and bad_build_check start every target with a `--` before the flags.
    CHECK(screen(FuzzTool::LoadFuzzer, { "--", "-seed=1337", "-runs=4", "corpus" }).has_value());
    CHECK_FALSE(screen(FuzzTool::LoadFuzzer, { "--", "--no-such-option" }).has_value());
    // Its own flags, corpus directories and input files go on to it.
    CHECK(screen(FuzzTool::LoadFuzzer, { "-max_len=262144", "-help=1", "out/fuzz/load", "crash-1" })
              .has_value());
}

TEST_CASE("FuzzTools.operandsAreCounted")
{
    auto const writer = parse(FuzzTool::SeedWriter, { "load", "out/seeds", "262144" });
    REQUIRE(writer.has_value());
    CHECK(*writer == std::vector<std::string> { "load", "out/seeds", "262144" });
    CHECK_FALSE(parse(FuzzTool::SeedWriter, { "load", "out/seeds" }).has_value());
    // The module writer's lane and engine set may be left out, the engine set first, and nothing more given.
    CHECK(parse(FuzzTool::ModuleWriter, { "a", "b" }).has_value());
    CHECK(parse(FuzzTool::ModuleWriter, { "a", "b", "production" }).has_value());
    CHECK(parse(FuzzTool::ModuleWriter, { "a", "b", "production", "guard-pages" }).has_value());
    CHECK_FALSE(parse(FuzzTool::ModuleWriter, { "a" }).has_value());
    CHECK_FALSE(parse(FuzzTool::ModuleWriter, { "a", "b", "c", "d", "e" }).has_value());
    CHECK_FALSE(parse(FuzzTool::LoadFuzzer, {}).has_value());
    auto const inputs = parse(FuzzTool::LoadFuzzer, { "one", "two", "three" });
    REQUIRE(inputs.has_value());
    CHECK(inputs->size() == 3);
    // After `--`, a name like an option's is an input.
    auto const ended = parse(FuzzTool::TextFuzzer, { "--", "--help", "-x" });
    REQUIRE(ended.has_value());
    CHECK(*ended == std::vector<std::string> { "--help", "-x" });
}
