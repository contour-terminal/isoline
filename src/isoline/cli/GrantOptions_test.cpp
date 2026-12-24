// SPDX-License-Identifier: Apache-2.0
// `run`'s grants for a component (P14a Task 17): repeated `--dir`, `--read-only-dir` and `--env`, `--cwd`,
// and the guest's argument 0, its basename.
#include <core/testing/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/GrantOptions.hpp>
#include <isoline/cli/Verbs.hpp>

using isoline::cli::grantsFrom;
using isoline::cli::parseVerbArguments;
using isoline::cli::RunOptions;
using isoline::cli::VerbArguments;
using isoline::cli::VerbSyntax;
namespace wasi = isoline::wasi;

namespace
{

/// The syntax of `run`.
constexpr auto Run =
    VerbSyntax { .verb = "run", .options = RunOptions, .trailing = isoline::cli::TrailingArguments::Allowed };

/// The arguments of `run <tokens>`, which must parse.
[[nodiscard]] VerbArguments parsed(std::vector<std::string_view> const& tokens)
{
    auto arguments = parseVerbArguments(Run, tokens);
    INFO((arguments.has_value() ? std::string {} : arguments.error()));
    REQUIRE(arguments.has_value());
    return std::move(*arguments);
}

} // namespace

TEST_CASE("GrantOptions.parse")
{
    auto const environment = core::testing::FakeEnvironment { { { "HOME", "/home/me" } } };
    auto const arguments = parsed({ "--dir",
                                    "/a::/b",
                                    "--read-only-dir=C:\\x::/x",
                                    "--env",
                                    "X=1",
                                    "dir/cli-env.wasm",
                                    "--env",
                                    "HOME",
                                    "--env",
                                    "MISSING",
                                    "--dir",
                                    "/same",
                                    "--cwd",
                                    "/b",
                                    "a",
                                    "--dir",
                                    "42" });
    auto const grants = grantsFrom(arguments, &environment, arguments.input);
    REQUIRE(grants.has_value());
    CHECK(grants->arguments == std::vector<std::string> { "cli-env.wasm", "a", "--dir", "42" });
    REQUIRE(grants->directories.size() == 3);
    CHECK(grants->directories[0].hostDirectory == std::filesystem::path { "/a" });
    CHECK(grants->directories[0].guestPath == "/b");
    CHECK(grants->directories[0].access == wasi::DirectoryAccess::ReadWrite);
    CHECK(grants->directories[1].guestPath == "/same");
    CHECK(grants->directories[1].hostDirectory == std::filesystem::path { "/same" });
    CHECK(grants->directories[2].hostDirectory == std::filesystem::path { "C:\\x" });
    CHECK(grants->directories[2].guestPath == "/x");
    CHECK(grants->directories[2].access == wasi::DirectoryAccess::ReadOnly);
    REQUIRE(grants->environment.size() == 2);
    CHECK(grants->environment[0].name == "X");
    CHECK(grants->environment[0].value == "1");
    CHECK(grants->environment[1].name == "HOME");
    CHECK(grants->environment[1].value == "/home/me");
    CHECK(grants->initialWorkingDirectory == "/b");
}

TEST_CASE("GrantOptions.defaultGrantsNothing")
{
    auto const arguments = parsed({ "app.wasm" });
    auto const grants = grantsFrom(arguments, nullptr, arguments.input);
    REQUIRE(grants.has_value());
    CHECK(grants->arguments == std::vector<std::string> { "app.wasm" });
    CHECK(grants->directories.empty());
    CHECK(grants->environment.empty());
    CHECK_FALSE(grants->initialWorkingDirectory.has_value());
}

TEST_CASE("GrantOptions.refusals")
{
    for (auto const& tokens: { std::vector<std::string_view> { "--dir", "::/x", "app.wasm" },
                               std::vector<std::string_view> { "--read-only-dir", "/x::", "app.wasm" },
                               std::vector<std::string_view> { "--env", "=1", "app.wasm" } })
    {
        auto const arguments = parsed(tokens);
        auto const grants = grantsFrom(arguments, nullptr, arguments.input);
        REQUIRE_FALSE(grants.has_value());
        INFO(grants.error());
        CHECK(grants.error().contains("(--"));
    }
}
