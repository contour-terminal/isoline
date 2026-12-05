// SPDX-License-Identifier: Apache-2.0
#include <core/async/SyncRun.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <initializer_list>
#include <ios>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/testing/RequireGuardPages.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::cli::EngineChoiceNames;
using isoline::cli::ExitCode;
using isoline::cli::FeatureChoice;
using isoline::cli::runVerb;
using isoline::cli::VerbArguments;
using isoline::cli::VerbContext;
using isoline::cli::VerbOption;
using isoline::cli::testing::MemoryFiles;
using isoline::text::TextLimits;

namespace
{

/// A module of arithmetic: add, the n-th Fibonacci number, a start that does nothing, and a trap.
constexpr auto Arithmetic = std::string_view { R"wat((module
  (memory 1)
  (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1)))
  (func (export "fib") (param $n i32) (result i64)
    (local $a i64) (local $b i64) (local $next i64)
    (local.set $b (i64.const 1))
    (block $done
      (loop $step
        (br_if $done (i32.eqz (local.get $n)))
        (local.set $next (i64.add (local.get $a) (local.get $b)))
        (local.set $a (local.get $b))
        (local.set $b (local.get $next))
        (local.set $n (i32.sub (local.get $n) (i32.const 1)))
        (br $step)))
    (local.get $a))
  (func (export "pair") (param f64) (result f64 f32) (local.get 0) (f32.const nan:0x200000))
  (func (export "_start"))
  (func (export "crash") unreachable)
  (func (export "load") (param i32) (result i32) (i32.load (local.get 0)))
  (global (export "g") i32 (i32.const 0)))
)wat" };

/// A run's world: in-memory files, and what it printed.
struct Harness
{
    MemoryFiles files;
    std::ostringstream output;
    std::ostringstream diagnostics;
    isoline::cli::testing::ToolEnvironmentFixture tool {};
    TextLimits limits {};

    /// Runs `isoline run @p input`, `--engine @p engine` where it is not empty, `--invoke @p invoke`
    /// where it is not empty, with @p trailing after them.
    [[nodiscard]] ExitCode run(std::string_view input,
                               std::string_view invoke = {},
                               std::initializer_list<std::string_view> trailing = {},
                               std::string_view engine = {})
    {
        auto arguments = VerbArguments { .input = std::string { input }, .options = {}, .trailing = {} };
        if (!invoke.empty())
            arguments.options[static_cast<std::size_t>(VerbOption::Invoke)] = std::string { invoke };
        if (!engine.empty())
            arguments.options[static_cast<std::size_t>(VerbOption::Engine)] = std::string { engine };
        for (auto const argument: trailing)
            arguments.trailing.emplace_back(argument);
        auto const context = VerbContext { .files = files,
                                           .output = output,
                                           .diagnostics = diagnostics,
                                           .environment = tool.environment,
                                           .features = FeatureChoice::All,
                                           .limits = limits };
        return core::async::syncRun(runVerb(context, std::move(arguments)));
    }
};

/// The engines this host runs: every --engine value but the compiled one where it has no backend.
std::vector<std::string_view> runnableEngines()
{
    auto engines = std::vector<std::string_view> {};
    for (auto const name: EngineChoiceNames)
        if (name != "compiled" || !isoline::api::bestExecutionEngine().compiledUnavailable)
            engines.push_back(name);
    return engines;
}

} // namespace

TEST_CASE("Run.invokesAnExport")
{
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    SECTION("of a text module")
    {
        CHECK(harness.run("a.wat", "add", { "2", "3" }) == ExitCode::Success);
        CHECK(harness.output.str() == "5\n");
        CHECK(harness.diagnostics.str().empty());
    }
    SECTION("of a binary, its results one per line")
    {
        auto const bytes = isoline::text::compileText(Arithmetic, TextLimits {}, isoline::text::CoreForms);
        REQUIRE(bytes.has_value());
        harness.files.files["a.wasm"] = *bytes;
        CHECK(harness.run("a.wasm", "pair", { "0.1" }) == ExitCode::Success);
        CHECK(harness.output.str() == "0.1\nnan:0x200000\n");
    }
    SECTION("a signed argument and an unsigned one of the same bits")
    {
        CHECK(harness.run("a.wat", "add", { "-1", "4294967295" }) == ExitCode::Success);
        CHECK(harness.output.str() == "-2\n");
    }
}

TEST_CASE("Run.runsOnEveryEngine")
{
    for (auto const engine: runnableEngines())
    {
        INFO(engine);
        auto harness = Harness {};
        harness.files.add("a.wat", Arithmetic);
        CHECK(harness.run("a.wat", "fib", { "10" }, engine) == ExitCode::Success);
        CHECK(harness.output.str() == "55\n");
        CHECK(harness.run("a.wat", "crash", {}, engine) == ExitCode::Trapped);
        CHECK(harness.diagnostics.str() == "a.wat: trap: unreachable\n");
    }
}

TEST_CASE("Run.defaultsToStart")
{
    auto harness = Harness {};
    SECTION("_start [] -> [] runs")
    {
        harness.files.add("a.wat", Arithmetic);
        CHECK(harness.run("a.wat") == ExitCode::Success);
        CHECK(harness.output.str().empty());
        CHECK(harness.diagnostics.str().empty());
    }
    SECTION("a module without _start lists its functions")
    {
        harness.files.add(
            "a.wat", R"wat((module (func (export "f")) (func (export "g")) (memory (export "m") 1)))wat");
        CHECK(harness.run("a.wat") == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str()
              == "a.wat: error: no exported function _start; it exports these functions: f, g\n");
    }
    SECTION("a module that exports no function")
    {
        harness.files.add("a.wat", "(module)");
        CHECK(harness.run("a.wat") == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str()
              == "a.wat: error: no exported function _start; it exports these functions: none\n");
    }
}

TEST_CASE("Run.refusesWhatItCannotCall")
{
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    SECTION("an export that is no function")
    {
        CHECK(harness.run("a.wat", "g") == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str().starts_with("a.wat: error: no exported function g; "));
    }
    SECTION("too few arguments")
    {
        CHECK(harness.run("a.wat", "add", { "1" }) == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str() == "a.wat: error: add takes 2 arguments, 1 given\n");
    }
    SECTION("an argument of another type")
    {
        CHECK(harness.run("a.wat", "add", { "1", "2.5" }) == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str() == "a.wat: error: argument 2 of add: '2.5' is not an i32\n");
    }
    SECTION("a vector parameter")
    {
        // The interpreter's: the compiled engine does not compile vectors yet.
        harness.files.add("b.wat", R"wat((module (func (export "vector") (param v128))))wat");
        CHECK(harness.run("b.wat", "vector", { "0" }, "interpreter") == ExitCode::ToolFailure);
        CHECK(harness.diagnostics.str()
              == "b.wat: error: argument 1 of vector: a parameter of type v128 cannot be given as an "
                 "argument\n");
    }
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.trapExitsThree")
{
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    SECTION("unreachable")
    {
        CHECK(harness.run("a.wat", "crash") == ExitCode::Trapped);
        CHECK(harness.diagnostics.str() == "a.wat: trap: unreachable\n");
    }
    SECTION("a load out of bounds")
    {
        CHECK(harness.run("a.wat", "load", { "65536" }) == ExitCode::Trapped);
        CHECK(harness.diagnostics.str() == "a.wat: trap: out of bounds memory access\n");
    }
    SECTION("a start function that traps, while instantiating")
    {
        harness.files.add("b.wat", "(module (func $s unreachable) (start $s) (func (export \"_start\")))");
        CHECK(harness.run("b.wat") == ExitCode::Trapped);
        CHECK(harness.diagnostics.str() == "b.wat: trap: unreachable\n");
    }
    SECTION("a table past the store's limit, while instantiating")
    {
        harness.files.add("b.wat", "(module (table 10000001 funcref) (func (export \"_start\")))");
        CHECK(harness.run("b.wat") == ExitCode::Trapped);
        CHECK(harness.diagnostics.str().starts_with("b.wat: trap: "));
    }
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.refusesImports")
{
    // The function's body does not validate, so a load would refuse it as invalid: the import is refused
    // first, by decoding alone, before any engine compiles it.
    auto harness = Harness {};
    harness.files.add("a.wat",
                      R"wat((module (import "env" "f" (func)) (func (export "_start") (result i32))))wat");
    CHECK(harness.run("a.wat") == ExitCode::InputRefused);
    CHECK(harness.diagnostics.str()
          == "a.wat: error: core modules run without host imports; import `env.f` is not provided\n");
}

TEST_CASE("Run.refusesWhatItCannotRun")
{
    auto harness = Harness {};
    SECTION("a component")
    {
        harness.files.add("a.wat", "(component)");
        CHECK(harness.run("a.wat") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str() == "a.wat: error: components run with WASI 0.3 (not yet)\n");
    }
    SECTION("malformed text")
    {
        harness.files.add("a.wat", "(module (func (export \"_start\") (i32.nope)))");
        CHECK(harness.run("a.wat") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str().starts_with("a.wat:1:"));
    }
    SECTION("an invalid module")
    {
        harness.files.add("a.wat", "(module (func (export \"_start\") (result i32)))");
        CHECK(harness.run("a.wat") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str().starts_with("a.wat: error: function 0"));
    }
    SECTION("a binary that does not decode")
    {
        harness.files.add("a.wasm", std::string_view { "\0asm\x01\0\0\0\x7f\0", 10 });
        CHECK(harness.run("a.wasm") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str().starts_with("a.wasm: error: "));
    }
    SECTION("an input shorter than a binary's magic number is text")
    {
        harness.files.add("a.wasm", std::string_view { "\0as", 3 });
        CHECK(harness.run("a.wasm") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str().starts_with("a.wasm:1:"));
    }
    SECTION("a missing input")
    {
        CHECK(harness.run("nothing.wasm") == ExitCode::InputNotFound);
    }
    SECTION("an input past the limits of text and binaries")
    {
        harness.limits = TextLimits { .maxSourceBytes = 8, .maxModuleBytes = 8 };
        harness.files.add("a.wat", Arithmetic);
        CHECK(harness.run("a.wat") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str() == "a.wat: error: larger than the limit of 8 bytes\n");
    }
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.holdsABinaryToTheModuleLimit")
{
    // The text limit is far above the module limit: a binary is held to the module limit all the same, before
    // a byte of it is decoded (else its import would be refused first).
    auto harness = Harness {};
    harness.limits = TextLimits { .maxSourceBytes = std::size_t { 1 } << 20, .maxModuleBytes = 16 };
    auto const bytes =
        isoline::text::compileText(R"wat((module (import "env" "f" (func)) (func (export "_start"))))wat",
                                   TextLimits {},
                                   isoline::text::CoreForms);
    REQUIRE(bytes.has_value());
    REQUIRE(bytes->size() > 16);
    SECTION("a .wasm is read no further than the module limit")
    {
        harness.files.files["a.wasm"] = *bytes;
        CHECK(harness.run("a.wasm") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str() == "a.wasm: error: larger than the limit of 16 bytes\n");
    }
    SECTION("a binary under another name, read as possible text, is refused once read")
    {
        harness.files.files["a.bin"] = *bytes;
        CHECK(harness.run("a.bin") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str()
              == std::format("a.bin: error: its module of {} bytes is larger than the limit of 16 bytes\n",
                             bytes->size()));
    }
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.failsWhereItsResultsCannotBeWritten")
{
    // A stream that refuses what it is given, as standard output on a full disk does.
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    harness.output.setstate(std::ios::badbit);
    CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::ToolFailure);
    CHECK(harness.diagnostics.str() == "a.wat: error: cannot write its results to standard output\n");
}

TEST_CASE("Run.fitsTheStoreToASmallThread")
{
    // A thread that holds fewer nestings than the store's default limit, as Windows' 1 MiB main thread does
    // a debug interpreter's: a store as given would be refused (NativeStackTooSmall), one fitted to the
    // thread runs with fewer nestings. The thread has half the stack the limit needs, and room for the
    // fitting's reserve and the run's own frames.
    auto const engine = isoline::api::ExecutionEngine::Interpreter;
    auto const needed = isoline::api::engines::rowOf(engine)->threadStack(
        isoline::api::EngineConfig { .engine = engine }, isoline::runtime::StoreLimits {});
    auto const stackBytes = static_cast<std::size_t>(needed / 2) + isoline::api::DefaultReservedStackBytes
                            + (std::size_t { 128 } << 10U);
    if (stackBytes >= needed)
        SKIP("this build's nestings are too small for a thread to hold fewer of them than the limit");
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    auto exit = std::optional<ExitCode> {};
    auto const ran = isoline::runtime::testing::runOnSmallStack(
        stackBytes, [&] { exit = harness.run("a.wat", "fib", { "10" }, "interpreter"); });
    REQUIRE(ran.has_value());
    CHECK(harness.diagnostics.str().empty());
    CHECK(exit == ExitCode::Success);
    CHECK(harness.output.str() == "55\n");
}

TEST_CASE("Run.guardPagesTrapsOutOfBounds", "[guardpages]")
{
    isoline::execution::testing::requireGuardPageCode();
    // The system's own fault interception: a stray load faults on a guard page and ends as a trap. The memory
    // is the engine's own, reserved with the layout the code relies on.
    auto harness = Harness {};
    auto provider = isoline::cli::FaultHandlerProvider { isoline::execution::FaultHandlerConfig {},
                                                         isoline::platform::systemFaultInterception() };
    auto environment = isoline::cli::ToolEnvironment { .fileSystem = harness.tool.environment.fileSystem,
                                                       .random = harness.tool.environment.random,
                                                       .clock = harness.tool.environment.clock,
                                                       .cpuProbe = harness.tool.cpuProbe,
                                                       .pageSizeProbe = harness.tool.pageSizeProbe,
                                                       .faultHandlers = provider,
                                                       .directories = std::nullopt,
                                                       .workingDirectory = std::nullopt };
    harness.files.add("a.wat", Arithmetic);
    auto arguments = VerbArguments { .input = "a.wat", .options = {}, .trailing = { "65536" } };
    arguments.options[static_cast<std::size_t>(VerbOption::Engine)] = "compiled";
    arguments.options[static_cast<std::size_t>(VerbOption::Bounds)] = "guard-pages";
    arguments.options[static_cast<std::size_t>(VerbOption::Invoke)] = "load";
    auto const context = VerbContext { .files = harness.files,
                                       .output = harness.output,
                                       .diagnostics = harness.diagnostics,
                                       .environment = environment,
                                       .features = FeatureChoice::All,
                                       .limits = harness.limits };
    auto const exit = core::async::syncRun(runVerb(context, std::move(arguments)));
    CHECK(exit == ExitCode::Trapped);
    CHECK(harness.diagnostics.str() == "a.wat: trap: out of bounds memory access\n");
}
