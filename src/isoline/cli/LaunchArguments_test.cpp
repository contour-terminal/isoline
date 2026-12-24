// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/LaunchArguments.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/json/Reader.hpp>

using isoline::cli::launchKeyOf;
using isoline::cli::LaunchPlan;
using isoline::cli::launchPlanFrom;
using isoline::cli::VerbOption;

namespace
{

/// The plan of a launch, which must be right.
[[nodiscard]] LaunchPlan planOf(std::string_view launch)
{
    auto const arguments = isoline::json::read(launch);
    REQUIRE(arguments.has_value());
    auto plan = launchPlanFrom(*arguments);
    INFO((plan ? std::string {} : plan.error()));
    REQUIRE(plan.has_value());
    return *std::move(plan);
}

/// What is wrong with a launch, which must not be right.
[[nodiscard]] std::string refusalOf(std::string_view launch)
{
    auto const arguments = isoline::json::read(launch);
    REQUIRE(arguments.has_value());
    auto const plan = launchPlanFrom(*arguments);
    REQUIRE_FALSE(plan.has_value());
    return plan.error();
}

} // namespace

TEST_CASE("LaunchArguments.keysAreRunsOptions")
{
    CHECK(launchKeyOf(VerbOption::Directory) == "dir");
    CHECK(launchKeyOf(VerbOption::ReadOnlyDirectory) == "readOnlyDir");
    CHECK(launchKeyOf(VerbOption::InheritNetwork) == "inheritNetwork");
    CHECK(launchKeyOf(VerbOption::WasiCallLog) == "wasiCallLog");
    // `cwd` is the host's directory in every editor.
    CHECK(launchKeyOf(VerbOption::WorkingDirectory) == "guestCwd");
    // Every option of `run` that a launch takes has a key of its own.
    auto keys = std::vector<std::string> { "program", "args", "cwd", "stdin", "stdout", "stderr" };
    for (auto const option: isoline::cli::RunOptions)
        if (!std::ranges::contains(isoline::cli::OptionsNoLaunchTakes, option))
            keys.push_back(launchKeyOf(option));
    std::ranges::sort(keys);
    CHECK(std::ranges::adjacent_find(keys) == keys.end());
}

TEST_CASE("LaunchArguments.theOptionsOfRun")
{
    auto const plan = planOf(R"({"program":"a.wasm","dir":["data","x::/y"],"readOnlyDir":["/ro::r"],
        "env":{"A":"1","B":null,"C":"x=y"},"guestCwd":"/y","allowConnect":["127.0.0.1:80"],"allowLookup":["*"],
        "inheritNetwork":true,"tlsTrust":"system","features":"wasm3","invoke":"f"})");
    auto const& command = plan.command;
    CHECK(command.input == "a.wasm");
    CHECK(command.option(VerbOption::Engine) == "interpreter");
    CHECK(command.values(VerbOption::Directory) == std::vector<std::string> { "data::data", "x::/y" });
    CHECK(command.values(VerbOption::ReadOnlyDirectory) == std::vector<std::string> { "/ro::r" });
    CHECK(command.values(VerbOption::Environment) == std::vector<std::string> { "A=1", "B", "C=x=y" });
    CHECK(command.option(VerbOption::WorkingDirectory) == "/y");
    CHECK(command.values(VerbOption::AllowConnect) == std::vector<std::string> { "127.0.0.1:80" });
    CHECK(command.values(VerbOption::AllowLookup) == std::vector<std::string> { "*" });
    CHECK(command.isGiven(VerbOption::InheritNetwork));
    CHECK(command.option(VerbOption::TlsTrust) == "system");
    CHECK(command.option(VerbOption::Features) == "wasm3");
    CHECK(command.option(VerbOption::Invoke) == "f");
    CHECK_FALSE(
        planOf(R"({"program":"a","inheritNetwork":false})").command.isGiven(VerbOption::InheritNetwork));
}

TEST_CASE("LaunchArguments.theKeysOfItsOwn")
{
    auto const plan =
        planOf(R"({"program":"a.wasm","args":["-x","--dir=no","--"],"invokeArgs":["-1"],"stdin":"in",
        "stdout":"out","stderr":"err","formatters":["r.json"],"symbolFiles":["a.debug.wasm"],
        "sourceMap":{"/build":"/home"},"maxSteps":7,"maxCompileBytes":8,"stopOnEntry":true,"typo":1})");
    CHECK(plan.arguments == std::vector<std::string> { "-x", "--dir=no", "--" });
    CHECK(plan.invokeArguments == std::vector<std::string> { "-1" });
    CHECK(plan.command.trailing.empty());
    CHECK(plan.input == "in");
    CHECK(plan.output == "out");
    CHECK(plan.error == "err");
    CHECK(plan.formatters == std::vector<std::string> { "r.json" });
    CHECK(plan.symbolFiles == std::vector<std::string> { "a.debug.wasm" });
    REQUIRE(plan.sourceMap.size() == 1);
    CHECK(plan.sourceMap[0].debugInformation == "/build");
    CHECK(plan.sourceMap[0].client == "/home");
    CHECK(plan.maxSteps == 7);
    CHECK(plan.maxCompileBytes == 8);
    // The session reads the one, and warns of the other.
    CHECK_FALSE(std::ranges::contains(plan.usedKeys, "stopOnEntry"));
    CHECK_FALSE(std::ranges::contains(plan.usedKeys, "typo"));
    CHECK(std::ranges::contains(plan.usedKeys, "program"));
    CHECK(std::ranges::contains(plan.usedKeys, "maxSteps"));

    auto const pairs = planOf(R"({"program":"a","sourceMap":[["/b","/2"],["/a","/1"]]})").sourceMap;
    REQUIRE(pairs.size() == 2);
    CHECK(pairs[0].debugInformation == "/b");
    CHECK(pairs[1].client == "/1");
}

TEST_CASE("LaunchArguments.relativePathsAreFromTheLaunchsDirectory")
{
    auto const plan = planOf(R"({"cwd":"base","program":"a.wasm","dir":["data"],"readOnlyDir":["ro::r"],
        "stdin":"in","symbolFiles":["s"],"tlsTrust":"ca.pem","wasiCallLog":"log","guestCwd":"data"})");
    CHECK(plan.command.input == "base/a.wasm");
    // The guest's name for it is the launch's.
    CHECK(plan.command.values(VerbOption::Directory) == std::vector<std::string> { "base/data::data" });
    CHECK(plan.command.values(VerbOption::ReadOnlyDirectory) == std::vector<std::string> { "base/ro::r" });
    CHECK(plan.input == "base/in");
    CHECK(plan.symbolFiles == std::vector<std::string> { "base/s" });
    CHECK(plan.command.option(VerbOption::TlsTrust) == "base/ca.pem");
    CHECK(plan.command.option(VerbOption::WasiCallLog) == "base/log");
    CHECK(plan.command.option(VerbOption::WorkingDirectory) == "data");
    CHECK(planOf(R"({"cwd":"base","program":"a","tlsTrust":"system"})").command.option(VerbOption::TlsTrust)
          == "system");
    // The standard streams are the client's: `-` is a file of that name.
    CHECK(planOf(R"({"program":"-","stdin":"-"})").command.input == "./-");
    CHECK(planOf(R"({"program":"-","stdin":"-"})").input == "./-");
    // A program called as an option is.
    CHECK(planOf(R"({"program":"--dir"})").command.input == "--dir");
}

TEST_CASE("LaunchArguments.whatIsWrongIsNamed")
{
    struct Row
    {
        std::string_view launch;
        std::string_view named;
    };
    for (auto const& [launch, named]: {
             Row { "[]", "arguments" },
             Row { "{}", "`program`" },
             Row { R"({"program":1})", "`program`" },
             Row { R"({"program":""})", "`program`" },
             Row { R"({"program":"a","args":"x"})", "`args`" },
             Row { R"({"program":"a","args":[1]})", "`args`" },
             Row { R"({"program":"a","cwd":1})", "`cwd`" },
             Row { R"({"program":"a","dir":"x"})", "`dir`" },
             Row { R"({"program":"a","env":["A=1"]})", "`env`" },
             Row { R"({"program":"a","env":{"A":1}})", "`env`" },
             Row { R"({"program":"a","env":{"A=B":null}})", "A=B" },
             Row { R"({"program":"a","inheritNetwork":"yes"})", "`inheritNetwork`" },
             Row { R"({"program":"a","features":"wasm9"})", "unknown feature set 'wasm9'" },
             Row { R"({"program":"a","dispatch":"quick"})", "`dispatch`" },
             Row { R"({"program":"a","maxSteps":-1})", "`maxSteps`" },
             Row { R"({"program":"a","sourceMap":["/a"]})", "`sourceMap`" },
             Row { R"({"program":"a","sourceMap":[["/a"]]})", "`sourceMap`" },
             Row { R"({"program":"a","sourceMap":{"/a":1}})", "`sourceMap`" },
             Row { R"({"program":"a","sourceMap":1})", "`sourceMap`" },
         })
    {
        CAPTURE(launch);
        CHECK(refusalOf(launch).contains(named));
    }
}
