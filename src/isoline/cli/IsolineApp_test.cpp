// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>
#include <core/async/Task.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <ios>
#include <iostream>
#include <new>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/IsolineApp.hpp>
#include <isoline/cli/ToolRuntime.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::cli::ExitCode;
using isoline::cli::IsolineApp;
using isoline::cli::OutputRule;
using isoline::cli::Refusals;
using isoline::cli::rowOf;
using isoline::cli::SuccessMeaning;
using isoline::cli::ToolRuntime;
using isoline::cli::TrailingArguments;
using isoline::cli::VerbArguments;
using isoline::cli::VerbContext;
using isoline::cli::VerbOption;
using isoline::cli::VerbRow;
using isoline::cli::Verbs;
using isoline::cli::testing::MemoryFiles;
using isoline::text::TextLimits;

namespace
{

/// An environment that holds no variable.
class EmptyEnvironment final: public core::Environment
{
  public:
    [[nodiscard]] std::optional<std::string> get(std::string_view) const override { return std::nullopt; }
};

/// The tool over in-memory files, run with argument lists.
struct Tool
{
    EmptyEnvironment environment;
    MemoryFiles files;
    std::ostringstream output;
    std::ostringstream diagnostics;
    ToolRuntime runtime;
    isoline::cli::testing::ToolEnvironmentFixture tool {};

    /// Runs `isoline` with @p arguments.
    /// @return Its exit code.
    [[nodiscard]] ExitCode run(std::vector<char const*> arguments, std::span<VerbRow const> verbs = Verbs)
    {
        arguments.insert(arguments.begin(), "isoline");
        auto app = IsolineApp { environment,
                                files,
                                IsolineApp::Streams { .output = output, .diagnostics = diagnostics },
                                runtime,
                                tool.environment,
                                TextLimits {},
                                verbs };
        return static_cast<ExitCode>(app.run(static_cast<int>(arguments.size()), arguments.data()));
    }
};

} // namespace

TEST_CASE("IsolineApp.optionsAroundTheInput")
{
    auto tool = Tool {};
    tool.files.add("a.wat", "(module)");
    SECTION("after it")
    {
        CHECK(tool.run({ "compile", "a.wat", "-o", "a.wasm" }) == ExitCode::Success);
    }
    SECTION("before it")
    {
        CHECK(tool.run({ "compile", "--output", "a.wasm", "a.wat" }) == ExitCode::Success);
    }
    SECTION("on both sides")
    {
        CHECK(tool.run({ "compile", "--features", "wasm3", "a.wat", "--output=a.wasm" })
              == ExitCode::Success);
    }
    CHECK(tool.diagnostics.str().empty());
    CHECK(tool.files.files.contains("a.wasm"));
}

TEST_CASE("IsolineApp.features")
{
    auto tool = Tool {};
    tool.files.add("a.wat",
                   "(module (func (param i64 i64 i64 i64) (result i64 i64)"
                   " local.get 0 local.get 1 local.get 2 local.get 3 i64.add128))");
    CHECK(tool.run({ "compile", "a.wat", "-o", "a.wasm" }) == ExitCode::Success);
    CHECK(tool.run({ "compile", "a.wat", "-o", "b.wasm", "--features", "all" }) == ExitCode::Success);
    // The option after the input wins over the one before it.
    CHECK(tool.run({ "compile", "--features", "all", "a.wat", "-o", "c.wasm", "--features", "wasm3" })
          == ExitCode::InputRefused);
    CHECK(tool.run({ "compile", "--features", "wasm3", "a.wat", "-o", "c.wasm" }) == ExitCode::InputRefused);
    CHECK_FALSE(tool.files.files.contains("c.wasm"));
    CHECK(tool.run({ "disassemble", "a.wasm", "-o", "a.wat", "--features", "wasm3" })
          == ExitCode::InputRefused);
}

TEST_CASE("IsolineApp.commandLineRefused")
{
    auto tool = Tool {};
    tool.files.add("a.wat", "(module)");
    auto const refused = [&](std::vector<char const*> arguments, std::string_view message) {
        tool.diagnostics.str({});
        auto const code = tool.run(std::move(arguments));
        CHECK(code == ExitCode::ToolFailure);
        auto const diagnostics = tool.diagnostics.str();
        INFO(diagnostics);
        CHECK(diagnostics.starts_with(std::string { "isoline: " } + std::string { message }));
        CHECK(diagnostics.contains("compile"));
        CHECK(diagnostics.contains("disassemble"));
    };
    refused({}, "no verb given");
    refused({ "assemble", "a.wat" }, "Unexpected argument");
    refused({ "compile", "a.wat" }, "no output given (-o, --output)");
    refused({ "compile", "-o", "a.wasm" }, "no input given");
    refused({ "compile", "a.wat", "b.wat", "-o", "a.wasm" }, "Unexpected argument");
    refused({ "compile", "--unknown", "a.wat", "-o", "a.wasm" }, "Unknown option");
    refused({ "compile", "a.wat", "-o", "a.wasm", "--unknown" }, "Unknown option");
    refused({ "compile", "a.wat", "-o", "a.wasm", "--features", "wasm9" },
            "unknown feature set 'wasm9' (all, wasm3)");
    refused({ "compile", "a.wat", "--output=" }, "the output is empty (-o, --output)");
    refused({ "compile", "a.wat", "-o", "a.wasm", "--features=" }, "unknown feature set '' (all, wasm3)");
    refused({ "compile", "-o", "a.wasm", "--", "a.wat", "--features", "wasm3" }, "Unexpected argument");
    CHECK_FALSE(tool.files.files.contains("a.wasm"));
}

namespace
{

/// A verb that runs out of memory.
core::async::Task<ExitCode> exhaust(VerbContext /*context*/, VerbArguments /*arguments*/)
{
    throw std::bad_alloc {};
    co_return ExitCode::Success;
}

/// A verb that fails in a way the tool has no row for.
core::async::Task<ExitCode> breakDown(VerbContext /*context*/, VerbArguments /*arguments*/)
{
    throw std::runtime_error { "broken" };
    co_return ExitCode::Success;
}

/// A verb that throws what is no exception.
core::async::Task<ExitCode> throwNumber(VerbContext /*context*/, VerbArguments /*arguments*/)
{
    throw 42;
    co_return ExitCode::Success;
}

/// The options the throwing verbs take.
constexpr auto ThrowingOptions = std::to_array<VerbOption>({ VerbOption::Output });

constexpr auto ThrowingVerbs = std::to_array<VerbRow>({
    { .name = "exhaust",
      .help = "Runs out of memory.",
      .options = ThrowingOptions,
      .output = OutputRule::Required,
      .trailing = TrailingArguments::Refused,
      .run = &exhaust },
    { .name = "break",
      .help = "Fails.",
      .options = ThrowingOptions,
      .output = OutputRule::Required,
      .trailing = TrailingArguments::Refused,
      .run = &breakDown },
    { .name = "throw",
      .help = "Throws a number.",
      .options = ThrowingOptions,
      .output = OutputRule::Required,
      .trailing = TrailingArguments::Refused,
      .run = &throwNumber },
});

} // namespace

TEST_CASE("IsolineApp.exceptionsAreReported")
{
    auto tool = Tool {};
    auto const run = [&](char const* verb) {
        tool.diagnostics.str({});
        return tool.run({ verb, "a.wat", "-o", "a.wasm" }, ThrowingVerbs);
    };
    CHECK(run("exhaust") == ExitCode::ToolFailure);
    CHECK(tool.diagnostics.str() == "isoline: error: out of memory\n");
    CHECK(run("break") == ExitCode::ToolFailure);
    CHECK(tool.diagnostics.str() == "isoline: error: internal error: broken\n");
    CHECK(run("throw") == ExitCode::ToolFailure);
    CHECK(tool.diagnostics.str() == "isoline: error: internal error: an unknown exception\n");
}

namespace
{

/// A stream buffer that refuses every byte by throwing, as a closed standard output can.
class RefusingBuffer final: public std::streambuf
{
  protected:
    int_type overflow(int_type /*character*/) override { throw std::runtime_error { "refused" }; }
    std::streamsize xsputn(char const* /*text*/, std::streamsize /*count*/) override
    {
        throw std::runtime_error { "refused" };
    }
};

} // namespace

TEST_CASE("IsolineApp.coreCommands")
{
    // help, version and license are core-cpp's, run by App::run.
    auto tool = Tool {};
    CHECK(tool.run({ "version" }) == ExitCode::Success);
    CHECK(tool.diagnostics.str().empty());
    // App::run's own failure, EXIT_FAILURE, is no code of the band: it ends as an internal error does.
    // std::cout throws here, which App::run catches and reports on std::cerr.
    auto refusing = RefusingBuffer {};
    auto* const previous = std::cout.rdbuf(&refusing);
    auto const previousMask = std::cout.exceptions();
    std::cout.exceptions(std::ios::badbit);
    auto const code = tool.run({ "version" });
    std::cout.exceptions(previousMask);
    std::cout.clear();
    std::cout.rdbuf(previous);
    CHECK(code == ExitCode::ToolFailure);
}

namespace
{

/// The options of the recording verbs: those `run` takes (D14).
constexpr auto RecordedOptions = std::to_array<VerbOption>({
    VerbOption::Features,
    VerbOption::Engine,
    VerbOption::Bounds,
    VerbOption::Mode,
    VerbOption::CpuFeatures,
    VerbOption::Invoke,
    VerbOption::NoCache,
    VerbOption::CacheDirectory,
    VerbOption::CacheMaxBytes,
});

/// A verb that writes what it was given to the file `recorded`: its input, each option's value (`-`
/// where it was not given), then its trailing arguments.
core::async::Task<ExitCode> record(VerbContext context, VerbArguments arguments)
{
    auto text = std::format("input={}\n", arguments.input);
    for (auto const option: RecordedOptions)
        text += std::format("{}={} ({})\n",
                            rowOf(option).name,
                            arguments.isGiven(option) ? *arguments.option(option) : std::string { "-" },
                            arguments.value(option));
    text += "trailing=";
    for (auto const& argument: arguments.trailing)
        text += std::format("[{}]", argument);
    auto const written = context.files.write("recorded", std::as_bytes(std::span { text }));
    co_return written ? ExitCode::Success : ExitCode::ToolFailure;
}

constexpr auto RecordingVerbs = std::to_array<VerbRow>({
    { .name = "run",
      .help = "Records its arguments, trailing ones too.",
      .options = RecordedOptions,
      .output = OutputRule::None,
      .trailing = TrailingArguments::Allowed,
      .run = &record },
    { .name = "check",
      .help = "Records its arguments, refusing trailing ones.",
      .options = RecordedOptions,
      .output = OutputRule::None,
      .trailing = TrailingArguments::Refused,
      .run = &record },
});

} // namespace

namespace
{

constexpr auto VerbsWithoutAnInput = std::to_array<VerbRow>({
    { .name = "plain",
      .help = "Records its arguments, and takes no input.",
      .options = RecordedOptions,
      .operand = isoline::cli::OperandRule::None,
      .output = OutputRule::None,
      .trailing = TrailingArguments::Refused,
      .run = &record },
});

} // namespace

TEST_CASE("IsolineApp.aVerbWithoutAnInput")
{
    auto tool = Tool {};
    CHECK(tool.run({ "plain" }, VerbsWithoutAnInput) == ExitCode::Success);
    CHECK(tool.files.text("recorded").starts_with("input=\n"));
    CHECK(tool.run({ "plain", "--no-cache" }, VerbsWithoutAnInput) == ExitCode::Success);
    CHECK(tool.files.text("recorded").contains("no-cache= ()\n"));
    CHECK(tool.diagnostics.str().empty());
    CHECK(tool.run({ "plain", "a.wasm" }, VerbsWithoutAnInput) == ExitCode::ToolFailure);
    CHECK(tool.diagnostics.str().contains("a.wasm"));
    // Its usage names no input.
    CHECK_FALSE(tool.diagnostics.str().contains("INPUT"));
}

TEST_CASE("IsolineApp.runRefusesACacheLimitBelowItsMinimum")
{
    // Through the real verb table: `--cache-max-bytes 0` is a command-line error, 125, and nothing runs.
    auto tool = Tool {};
    tool.files.add("a.wat", "(module (func (export \"_start\")))");
    CHECK(tool.run({ "run", "a.wat", "--cache-max-bytes", "0" }) == ExitCode::ToolFailure);
    CHECK(tool.diagnostics.str().contains("--cache-max-bytes"));
    tool.diagnostics.str({});
    CHECK(tool.run({ "run", "a.wat", "--cache-max-bytes=0" }) == ExitCode::ToolFailure);
    CHECK(tool.diagnostics.str().contains("--cache-max-bytes"));
    tool.diagnostics.str({});
    CHECK(tool.run({ "run", "a.wat", "--no-cache", "--cache-max-bytes", "1" }) == ExitCode::Success);
    CHECK(tool.diagnostics.str().empty());
}

TEST_CASE("Verbs.optionChoicesAreValidated")
{
    auto tool = Tool {};
    auto const refused = [&](std::vector<char const*> arguments, std::string_view message) {
        tool.diagnostics.str({});
        auto const code = tool.run(std::move(arguments), RecordingVerbs);
        CHECK(code == ExitCode::ToolFailure);
        auto const diagnostics = tool.diagnostics.str();
        INFO(diagnostics);
        CHECK(diagnostics.starts_with(std::format("isoline: {}\n", message)));
    };
    refused({ "run", "a.wasm", "--bounds", "sideways" },
            "unknown bounds mode 'sideways' (explicit, guard-pages)");
    refused({ "run", "--engine=jit", "a.wasm" }, "unknown engine 'jit' (compiled, interpreter, reference)");
    refused({ "run", "a.wasm", "--mode", "fast" }, "unknown mode 'fast' (production, deterministic)");
    refused({ "run", "a.wasm", "--cpu-features", "all" }, "unknown CPU feature set 'all' (native, baseline)");
    refused({ "run", "a.wasm", "--features", "wasm9" }, "unknown feature set 'wasm9' (all, wasm3)");
    CHECK_FALSE(tool.files.files.contains("recorded"));
    SECTION("a value among the choices")
    {
        CHECK(tool.run({ "run", "a.wasm", "--bounds", "guard-pages" }, RecordingVerbs) == ExitCode::Success);
        CHECK(tool.files.text("recorded").contains("bounds=guard-pages (guard-pages)\n"));
    }
    SECTION("the defaults")
    {
        CHECK(tool.run({ "run", "a.wasm" }, RecordingVerbs) == ExitCode::Success);
        auto const recorded = tool.files.text("recorded");
        CHECK(recorded.contains("bounds=- (explicit)\n"));
        CHECK(recorded.contains("engine=- ()\n"));
        CHECK(recorded.contains("mode=- (production)\n"));
        CHECK(recorded.contains("cpu-features=- (native)\n"));
        CHECK(recorded.contains("invoke=- (_start)\n"));
        CHECK(recorded.contains("no-cache=- ()\n"));
        CHECK(recorded.contains("cache-max-bytes=- (268435456)\n"));
    }
    SECTION("an option a verb does not take")
    {
        tool.files.add("a.wat", "(module)");
        tool.diagnostics.str({});
        CHECK(tool.run({ "compile", "a.wat", "-o", "a.wasm", "--bounds", "explicit" })
              == ExitCode::ToolFailure);
        CHECK(tool.diagnostics.str().starts_with("isoline: Unknown option"));
        CHECK_FALSE(tool.files.files.contains("a.wasm"));
    }
}

TEST_CASE("IsolineApp.trailingArguments")
{
    auto tool = Tool {};
    auto const recorded = [&](std::vector<char const*> arguments) {
        tool.diagnostics.str({});
        tool.files.files.erase("recorded");
        auto const code = tool.run(std::move(arguments), RecordingVerbs);
        INFO(tool.diagnostics.str());
        REQUIRE(code == ExitCode::Success);
        return tool.files.text("recorded");
    };
    SECTION("they start at the first token after the input that is no option")
    {
        auto const text = recorded({ "run", "add.wasm", "--invoke", "add", "2", "3" });
        CHECK(text.starts_with("input=add.wasm\n"));
        CHECK(text.contains("invoke=add (add)\n"));
        CHECK(text.ends_with("trailing=[2][3]"));
    }
    SECTION("from there on, an option's spelling is an argument")
    {
        auto const text = recorded({ "run", "add.wasm", "2", "--invoke", "add" });
        CHECK(text.contains("invoke=- (_start)\n"));
        CHECK(text.ends_with("trailing=[2][--invoke][add]"));
    }
    SECTION("a -- after the input ends the options")
    {
        auto const text = recorded({ "run", "add.wasm", "--invoke", "f", "--", "-1", "--bounds", "x" });
        CHECK(text.contains("invoke=f (f)\n"));
        CHECK(text.contains("bounds=- (explicit)\n"));
        CHECK(text.ends_with("trailing=[-1][--bounds][x]"));
    }
    SECTION("a -- before the input ends them too")
    {
        auto const text = recorded({ "run", "--no-cache", "--", "add.wasm", "--invoke", "f" });
        CHECK(text.contains("no-cache= ()\n"));
        CHECK(text.contains("invoke=- (_start)\n"));
        CHECK(text.ends_with("trailing=[--invoke][f]"));
    }
    SECTION("a flag after the input")
    {
        auto const text = recorded({ "run", "add.wasm", "--no-cache", "--cache-dir", "/tmp/c" });
        CHECK(text.contains("no-cache= ()\n"));
        CHECK(text.contains("cache-dir=/tmp/c (/tmp/c)\n"));
        CHECK(text.ends_with("trailing="));
    }
    SECTION("after the input, only a token spelled like an option is one")
    {
        // A flag takes no yes or no there, and a bare option name is an argument.
        auto const text = recorded({ "run", "add.wasm", "--no-cache", "yes", "invoke", "f" });
        CHECK(text.contains("no-cache= ()\n"));
        CHECK(text.contains("invoke=- (_start)\n"));
        CHECK(text.ends_with("trailing=[yes][invoke][f]"));
    }
    SECTION("a value option there takes the next token, whatever its spelling")
    {
        auto const text = recorded({ "run", "add.wasm", "--invoke", "-f", "2", "-1" });
        CHECK(text.contains("invoke=-f (-f)\n"));
        CHECK(text.ends_with("trailing=[2][-1]"));
    }
    SECTION("a verb that refuses them")
    {
        CHECK(tool.run({ "check", "a.wasm", "2" }, RecordingVerbs) == ExitCode::ToolFailure);
        CHECK(tool.diagnostics.str().starts_with("isoline: Unexpected argument"));
        tool.diagnostics.str({});
        CHECK(tool.run({ "check", "--", "a.wasm", "2" }, RecordingVerbs) == ExitCode::ToolFailure);
        CHECK(tool.diagnostics.str().starts_with("isoline: Unexpected argument \"2\" after the input."));
        tool.diagnostics.str({});
        CHECK(tool.run({ "check", "a.wasm", "features", "all" }, RecordingVerbs) == ExitCode::ToolFailure);
        CHECK(
            tool.diagnostics.str().starts_with("isoline: Unexpected argument \"features\" after the input."));
        CHECK_FALSE(tool.files.files.contains("recorded"));
    }
}

TEST_CASE("IsolineApp.helpListsExitCodes")
{
    auto tool = Tool {};
    for (auto const* const spelling: { "help", "--help" })
    {
        tool.output.str({});
        CHECK(tool.run({ spelling }) == ExitCode::Success);
        auto const help = tool.output.str();
        INFO(help);
        CHECK(help.contains("isoline compile"));
        CHECK(help.contains("isoline run [engine ENGINE] [bounds BOUNDS] [mode MODE]"));
        CHECK(help.contains("isoline aot [output FILE]"));
        CHECK(help.contains("Runs a module (.wasm, .wat) or an object (.isoline)"));
        CHECK(help.contains("Exit status:"));
        CHECK(help.contains(std::format("      0  {}\n", SuccessMeaning)));
        for (auto const& row: Refusals)
            CHECK(help.contains(std::format("    {:>3}  {}\n", static_cast<int>(row.exitCode), row.meaning)));
    }
    CHECK(tool.diagnostics.str().empty());
}
