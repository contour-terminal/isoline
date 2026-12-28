// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>
#include <core/Utf8Path.hpp>
#include <core/testing/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <concepts>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cli/LaunchArguments.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/HostFile.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/wasi/Grants.hpp>

namespace json = isoline::json;

using isoline::cli::keysWithoutEffect;
using isoline::cli::launchKeyOf;
using isoline::cli::LaunchPlan;
using isoline::cli::launchPlanFrom;
using isoline::cli::ProgramKind;
using isoline::cli::VerbOption;

namespace
{

/// The plan of a launch, which must be right.
[[nodiscard]] LaunchPlan planOf(std::string_view launch, core::Environment const* environment = nullptr)
{
    auto const arguments = isoline::json::read(launch);
    REQUIRE(arguments.has_value());
    auto plan = launchPlanFrom(*arguments, environment);
    INFO((plan ? std::string {} : plan.error()));
    REQUIRE(plan.has_value());
    return *std::move(plan);
}

/// The path of @p name in @p directory, spelled as the system does: Windows joins the two with a backslash.
[[nodiscard]] std::string within(std::string_view directory, std::string_view name)
{
    return core::pathToUtf8(core::pathFromUtf8(directory).value() / core::pathFromUtf8(name).value());
}

/// A directory a launch grants.
struct Directory
{
    std::string host;
    std::string guest;
    bool isWritable;

    bool operator==(Directory const&) const = default;
};

[[nodiscard]] std::vector<Directory> directoriesOf(LaunchPlan const& plan)
{
    auto directories = std::vector<Directory> {};
    for (auto const& each: plan.grants.directories)
        directories.push_back({ .host = core::pathToUtf8(each.hostDirectory),
                                .guest = each.guestPath,
                                .isWritable = each.access == isoline::wasi::DirectoryAccess::ReadWrite });
    return directories;
}

/// What is wrong with a launch, which must not be right.
[[nodiscard]] std::string refusalOf(std::string_view launch)
{
    auto const arguments = isoline::json::read(launch);
    REQUIRE(arguments.has_value());
    auto const plan = launchPlanFrom(*arguments, nullptr);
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
    // What is granted is no text of a command line.
    CHECK_FALSE(command.isGiven(VerbOption::Directory));
    CHECK_FALSE(command.isGiven(VerbOption::ReadOnlyDirectory));
    CHECK_FALSE(command.isGiven(VerbOption::Environment));
    CHECK(directoriesOf(plan)
          == std::vector<Directory> { { "data", "data", true }, { "x", "/y", true }, { "/ro", "r", false } });
    CHECK(plan.grants.initialWorkingDirectory == "/y");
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
    CHECK(plan.grants.arguments == std::vector<std::string> { "a.wasm", "-x", "--dir=no", "--" });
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
    CHECK_FALSE(std::ranges::contains(plan.usedKeys, std::string_view { "stopOnEntry" }));
    CHECK_FALSE(std::ranges::contains(plan.usedKeys, std::string_view { "typo" }));
    CHECK(std::ranges::contains(plan.usedKeys, std::string_view { "program" }));
    CHECK(std::ranges::contains(plan.usedKeys, std::string_view { "maxSteps" }));

    auto const pairs = planOf(R"({"program":"a","sourceMap":[["/b","/2"],["/a","/1"]]})").sourceMap;
    REQUIRE(pairs.size() == 2);
    CHECK(pairs[0].debugInformation == "/b");
    CHECK(pairs[1].client == "/1");
}

TEST_CASE("LaunchArguments.relativePathsAreFromTheLaunchsDirectory")
{
    auto const plan = planOf(R"({"cwd":"base","program":"a.wasm","dir":["data"],"readOnlyDir":["ro::r"],
        "stdin":"in","symbolFiles":["s"],"tlsTrust":"ca.pem","wasiCallLog":"log","guestCwd":"data"})");
    CHECK(plan.command.input == within("base", "a.wasm"));
    // The guest's name for it is the launch's.
    CHECK(directoriesOf(plan)
          == std::vector<Directory> { { within("base", "data"), "data", true },
                                      { within("base", "ro"), "r", false } });
    CHECK(plan.input == within("base", "in"));
    CHECK(plan.symbolFiles == std::vector<std::string> { within("base", "s") });
    CHECK(plan.command.option(VerbOption::TlsTrust) == within("base", "ca.pem"));
    CHECK(plan.command.option(VerbOption::WasiCallLog) == within("base", "log"));
    CHECK(plan.command.option(VerbOption::WorkingDirectory) == "data");
    CHECK(planOf(R"({"cwd":"base","program":"a","tlsTrust":"system"})").command.option(VerbOption::TlsTrust)
          == "system");
    // The standard streams are the client's: `-` is a file of that name.
    CHECK(planOf(R"({"program":"-","stdin":"-"})").command.input == "./-");
    CHECK(planOf(R"({"program":"-","stdin":"-"})").input == "./-");
    // A program called as an option is.
    CHECK(planOf(R"({"program":"--dir"})").command.input == "--dir");
}

TEST_CASE("LaunchArguments.whatIsGrantedIsWhatIsAsked")
{
    // Everything that separates something on a command line, in every place.
    for (auto const name:
         { "a::b", "a::", "::a", " a b ", "-a", "--dir=x", "-", "--", "a=b", "$HOME", "a\"b" })
    {
        CAPTURE(name);
        auto launch = json::Object { { "program", name }, { "cwd", name } };
        launch.set("args", json::Array { json::Value { name } });
        launch.set("env", json::Object { { "V", name } });
        launch.set("guestCwd", name);
        launch.set("dir",
                   json::Array { json::Value { json::Object { { "host", name }, { "guest", name } } },
                                 json::Value { "data" } });
        launch.set("readOnlyDir", json::Array { json::Value { json::Object { { "host", name } } } });
        for (auto const key: { "stdin", "stdout", "stderr", "wasiCallLog", "tlsTrust", "invoke" })
            launch.set(key, name);
        auto const plan = launchPlanFrom(json::Value { std::move(launch) }, nullptr);
        INFO((plan ? std::string {} : plan.error()));
        REQUIRE(plan.has_value());
        auto const there = within(name, name);
        CHECK(directoriesOf(*plan)
              == std::vector<Directory> {
                  { there, name, true }, { within(name, "data"), "data", true }, { there, name, false } });
        // The program's name for itself is that of its file, which to Windows is not all of `a::b`.
        auto const called = core::pathToUtf8(core::pathFromUtf8(there).value().filename());
        CHECK(plan->grants.arguments == std::vector<std::string> { called, name });
        REQUIRE(plan->grants.environment.size() == 1);
        CHECK(plan->grants.environment[0].name == "V");
        CHECK(plan->grants.environment[0].value == name);
        CHECK(plan->grants.initialWorkingDirectory == name);
        CHECK(plan->command.input == there);
        CHECK(plan->command.option(VerbOption::Invoke) == name);
        CHECK(plan->command.option(VerbOption::WasiCallLog) == there);
        CHECK(plan->command.option(VerbOption::TlsTrust) == there);
        CHECK(plan->input == there);
        CHECK(plan->output == there);
        CHECK(plan->error == there);
    }
}

TEST_CASE("LaunchArguments.aVariableOfTheServersIsTakenByItsName")
{
    auto const environment = core::testing::FakeEnvironment { { { "B", "own=1" } } };
    auto const granted =
        planOf(R"({"program":"a","env":{"A":"1","B":null,"C":"x=y","D":null}})", &environment)
            .grants.environment;
    REQUIRE(granted.size() == 3);
    CHECK(granted[0].name + ':' + granted[0].value == "A:1");
    CHECK(granted[1].name + ':' + granted[1].value == "B:own=1");
    CHECK(granted[2].name + ':' + granted[2].value == "C:x=y");
    CHECK(planOf(R"({"program":"a","env":{"B":null}})").grants.environment.empty());
}

TEST_CASE("LaunchArguments.everyFileIsNotedWithItsUse")
{
    // A key that takes the name of a file has it in its row what becomes of that file.
    auto const reading = isoline::cli::launchKeysWith(isoline::cli::FileUse::Read);
    auto const writing = isoline::cli::launchKeysWith(isoline::cli::FileUse::Written);
    for (auto const& key: isoline::cli::launchKeys())
        for (auto const& value: { json::Value { "x" }, json::Value { json::Array { json::Value { "x" } } } })
        {
            CAPTURE(key);
            auto launch = json::Object { { "program", "a" } };
            launch.set(key, value);
            auto const plan = launchPlanFrom(json::Value { std::move(launch) }, nullptr);
            if (!plan.has_value() || key == "cwd")
                continue;
            CHECK(std::ranges::contains(plan->readFiles, std::string_view { "x" })
                  == std::ranges::contains(reading, key));
            CHECK(std::ranges::contains(plan->writtenFiles, std::string_view { "x" })
                  == std::ranges::contains(writing, key));
        }
    CHECK(planOf(R"({"program":"a","tlsTrust":"system"})").readFiles == std::vector<std::string> { "a" });
}

TEST_CASE("LaunchArguments.keysThatSayNothingToAProgram")
{
    auto const plan =
        planOf(R"({"program":"a","args":[],"invokeArgs":[],"stdin":"i","stdout":"o","env":{}})");
    CHECK(keysWithoutEffect(plan, ProgramKind::Component) == std::vector<std::string> { "invokeArgs" });
    CHECK(keysWithoutEffect(plan, ProgramKind::Module)
          == std::vector<std::string> { "args", "stdin", "env" });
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
             Row { R"({"program":"a","dir":[1]})", "`dir`" },
             Row { R"({"program":"a","dir":[""]})", "`dir` names no host directory" },
             Row { R"({"program":"a","dir":["::/x"]})", "`dir` names no host directory" },
             Row { R"({"program":"a","readOnlyDir":["x::"]})", "`readOnlyDir` names no guest path" },
             Row { R"({"program":"a","dir":[{"guest":"x"}]})", "`dir`" },
             Row { R"({"program":"a","dir":[{"host":"x","guest":1}]})", "`dir`" },
             Row { R"({"program":"a","dir":[{"host":"x","access":"ro"}]})", "`dir`" },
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
             Row { R"({"program":"a","sourceMap":[["/a",1]]})", "`sourceMap`" },
             Row { R"({"program":"a","sourceMap":1})", "`sourceMap`" },
         })
    {
        CAPTURE(launch);
        CHECK(refusalOf(launch).contains(named));
    }
}

TEST_CASE("LaunchArguments.aNameThatIsNoPath")
{
    // Only where a path is UTF-16, on Windows, is there such a name; elsewhere a path is any bytes.
    constexpr auto IsAnyName = std::same_as<std::filesystem::path::value_type, char>;
    auto const name = std::string { "\xff" };
    for (auto const& [key, value]:
         { std::pair { "cwd", json::Value { name } },
           std::pair { "dir", json::Value { json::Array { json::Value { name } } } } })
    {
        CAPTURE(key);
        auto launch = json::Object { { "program", "a" } };
        launch.set(key, value);
        auto const plan = launchPlanFrom(json::Value { std::move(launch) }, nullptr);
        CHECK(plan.has_value() == IsAnyName);
        if (!plan.has_value())
            CHECK(plan.error().contains("no path"));
    }
}

TEST_CASE("LaunchArguments.everyKeyIsDescribedWithAnExampleThatIsTaken")
{
    auto const descriptions = isoline::cli::describeLaunchKeys();
    auto keys = isoline::cli::launchKeys();
    // What the session reads itself.
    keys.insert(keys.end(), { "stopOnEntry", "noDebug", "builtInFormatters" });
    auto described = std::vector<std::string> {};
    for (auto const& each: descriptions)
        described.push_back(each.key);
    std::ranges::sort(keys);
    std::ranges::sort(described);
    CHECK(described == keys);

    for (auto const& each: descriptions)
    {
        INFO(each.key);
        CHECK_FALSE(each.type.empty());
        CHECK_FALSE(each.fallback.empty());
        CHECK_FALSE(each.does.empty());
        // Words of the command line, which mean nothing in a launch, or say the column beside them again.
        CHECK_FALSE(each.does.contains("Repeatable"));
        CHECK_FALSE(each.does.contains("default"));
        auto const program =
            each.key == "program" ? std::string {} : std::string { R"("program": "a.wasm", )" };
        static_cast<void>(planOf(std::format(R"({{ {}"{}": {} }})", program, each.key, each.example)));
    }
}

TEST_CASE("LaunchArguments.theVsCodeExtensionKnowsEveryKey")
{
    auto const path = std::filesystem::path { ISOLINE_SOURCE_DIR } / "editors/vscode/package.json";
    auto const text = isoline::cli::testing::readHostFile(path);
    auto const package = isoline::json::read(text);
    REQUIRE(package.has_value());
    auto const* const debuggers = (*package)["contributes"]["debuggers"].asArray();
    REQUIRE(debuggers != nullptr);
    REQUIRE(debuggers->size() == 1);
    auto const* const properties =
        debuggers->front()["configurationAttributes"]["launch"]["properties"].asObject();
    REQUIRE(properties != nullptr);

    auto known = std::vector<std::string> {};
    for (auto const& member: *properties)
        known.emplace_back(member.name);
    auto described = std::vector<std::string> {};
    for (auto const& each: isoline::cli::describeLaunchKeys())
        described.push_back(each.key);
    std::ranges::sort(known);
    std::ranges::sort(described);
    CHECK(known == described);
}
