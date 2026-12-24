// SPDX-License-Identifier: Apache-2.0
#include <core/async/SyncRun.hpp>
#include <core/fs/Descriptor.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <ios>
#include <optional>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/FaultHandlers.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/testing/SealWithBuild.hpp>
#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/DecoratedFileSystem.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/execution/testing/RequireGuardPages.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/testing/FailingDescriptor.hpp>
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

/// A fixed page size, as a host of larger pages reports.
class FixedPageSizeProbe final: public isoline::execution::IPageSizeProbe
{
  public:
    explicit FixedPageSizeProbe(std::uint64_t bytes) noexcept: _bytes { bytes } {}

    [[nodiscard]] std::uint64_t pageSize() const noexcept override { return _bytes; }

  private:
    std::uint64_t _bytes; ///< What it reports.
};

/// What a harness's tool environment is given in place of the fixture's own.
struct Overrides
{
    /// The CPU features the probe reports; the host's by default.
    isoline::compiler::machine::CpuFeatures cpu = isoline::execution::HostCpuFeatureProbe {}.features();
    isoline::api::IFaultHandlerProvider* faultHandlers =
        nullptr; ///< The fault handler's provider, if not the fixture's.
    isoline::execution::IPageSizeProbe const* pageSize = nullptr; ///< The page-size probe, if not the host's.
};

/// @return @p path as the in-memory model names it.
std::string modelPath(std::string const& path)
{
    return std::filesystem::path { "/" }.is_absolute() ? path : "C:/" + path;
}

/// A run's world: in-memory files, a user with a home whose file system counts its writes, and what it
/// printed.
struct Harness
{
    MemoryFiles files;
    std::ostringstream output;
    std::ostringstream diagnostics;
    isoline::cli::testing::ToolEnvironmentFixture tool;
    isoline::cli::testing::DecoratedFileSystem decorated;
    isoline::cli::ToolEnvironment environment;
    TextLimits limits {};
    isoline::cache::ObjectLimits objects {};
    /// The options every run is given besides its input, the export and the engine.
    std::vector<std::pair<VerbOption, std::string>> options;

    static isoline::cli::UserDirectories homeDirectories()
    {
        auto const root = std::filesystem::path { "/" }.is_absolute() ? std::string {} : std::string { "C:" };
        return isoline::cli::UserDirectories { .keyBase =
                                                   std::filesystem::path { root + "/home/user/.config" },
                                               .keyPath = { "isoline" },
                                               .cacheBase =
                                                   std::filesystem::path { root + "/home/user/.cache" },
                                               .cachePath = { "isoline" } };
    }

    explicit Harness(Overrides const& overrides = {}):
        tool { overrides.cpu },
        decorated { tool.files.model() },
        environment { .fileSystem = decorated,
                      .random = tool.random,
                      .clock = tool.files.clock(),
                      .cpuProbe = tool.cpuProbe,
                      .pageSizeProbe =
                          overrides.pageSize
                              ? *overrides.pageSize
                              : static_cast<isoline::execution::IPageSizeProbe const&>(tool.pageSizeProbe),
                      .faultHandlers =
                          overrides.faultHandlers ? *overrides.faultHandlers : tool.faultHandlers,
                      .alternateStack = tool.alternateStack,
                      .directories = homeDirectories(),
                      .workingDirectory = std::nullopt }
    {
        tool.files.model().addDirectory(modelPath("home/user"));
    }

    /// @return The context a verb runs with.
    [[nodiscard]] VerbContext context()
    {
        return VerbContext { .files = files,
                             .output = output,
                             .diagnostics = diagnostics,
                             .environment = environment,
                             .features = FeatureChoice::All,
                             .limits = limits,
                             .objects = objects };
    }

    /// @return Arguments for @p input with the harness's options.
    [[nodiscard]] VerbArguments argumentsFor(std::string_view input) const
    {
        auto arguments = VerbArguments { .input = std::string { input }, .options = {}, .trailing = {} };
        for (auto const& [option, value]: options)
            arguments.options[static_cast<std::size_t>(option)] = value;
        return arguments;
    }

    /// Runs `isoline run @p input`, `--engine @p engine` where it is not empty, `--invoke @p invoke`
    /// where it is not empty, with @p trailing after them.
    [[nodiscard]] ExitCode run(std::string_view input,
                               std::string_view invoke = {},
                               std::initializer_list<std::string_view> trailing = {},
                               std::string_view engine = {})
    {
        auto arguments = argumentsFor(input);
        if (!invoke.empty())
            arguments.options[static_cast<std::size_t>(VerbOption::Invoke)] = std::string { invoke };
        if (!engine.empty())
            arguments.options[static_cast<std::size_t>(VerbOption::Engine)] = std::string { engine };
        for (auto const argument: trailing)
            arguments.trailing.emplace_back(argument);
        return tool.files.run(runVerb(context(), std::move(arguments)));
    }

    /// Runs `isoline aot @p input -o app.isoline` with the harness's options.
    [[nodiscard]] ExitCode aot(std::string_view input)
    {
        auto arguments = argumentsFor(input);
        arguments.options[static_cast<std::size_t>(VerbOption::Output)] = "app.isoline";
        return tool.files.run(isoline::cli::aotVerb(context(), std::move(arguments)));
    }

    /// Whether @p path exists in the model.
    [[nodiscard]] bool exists(std::string const& path)
    {
        auto root = tool.files.root();
        return tool.files.run(root->statAt(core::fs::SymlinkPolicy::NoFollow, modelPath(path))).has_value();
    }

    /// @return How many writes the file system has seen.
    [[nodiscard]] std::size_t writes() { return decorated.faults().writes; }

    /// @return The key the tool opens (or makes).
    [[nodiscard]] isoline::cache::MacKey key()
    {
        auto opened = tool.files.run(isoline::cli::openToolKey(environment));
        REQUIRE(opened.has_value());
        return std::move(*opened);
    }

    /// @return The cache the tool opens (or makes), for a case to look into.
    [[nodiscard]] isoline::cli::ToolCache cache()
    {
        auto opened =
            tool.files.run(isoline::cli::openToolCache(environment, isoline::cli::ToolCacheOptions {}));
        REQUIRE(opened.has_value());
        return std::move(*opened);
    }

    /// @return The keys of the entries the cache holds.
    [[nodiscard]] std::vector<isoline::cache::CacheKey> entries()
    {
        auto const opened = cache();
        auto const scan = tool.files.run(opened.storage->scan(16));
        REQUIRE(scan.has_value());
        auto keys = std::vector<isoline::cache::CacheKey> {};
        for (auto const& entry: scan->oldest)
            keys.push_back(entry.key);
        return keys;
    }
};

/// A module whose only function adds.
constexpr auto Adder = std::string_view {
    R"wat((module (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1)))))wat"
};

/// Whether this host runs compiled code, which the cache holds.
bool compiledRuns()
{
    return !isoline::api::bestExecutionEngine().compiledUnavailable;
}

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

TEST_CASE("Run.aReactorIsInitializedBeforeAnExport")
{
    // `_initialize` traps where it is called again; `count` tells that it ran.
    constexpr auto Reactor = std::string_view { R"((module
  (global $count (mut i32) (i32.const 0))
  (func (export "_initialize")
    (if (global.get $count) (then unreachable))
    (global.set $count (i32.add (global.get $count) (i32.const 1))))
  (func (export "count") (result i32) (global.get $count))))" };
    auto harness = Harness {};
    harness.files.add("a.wat", Reactor);
    SECTION("before another export, once")
    {
        CHECK(harness.run("a.wat", "count") == ExitCode::Success);
        CHECK(harness.output.str() == "1\n");
        CHECK(harness.diagnostics.str().empty());
    }
    SECTION("not where it is what is invoked")
    {
        CHECK(harness.run("a.wat", "_initialize") == ExitCode::Success);
        CHECK(harness.diagnostics.str().empty());
    }
    SECTION("a command is not initialized")
    {
        harness.files.add("b.wat", R"((module
  (global $count (mut i32) (i32.const 0))
  (func (export "_initialize") (global.set $count (i32.const 1)))
  (func (export "_start"))
  (func (export "count") (result i32) (global.get $count))))");
        CHECK(harness.run("b.wat", "count") == ExitCode::Success);
        CHECK(harness.output.str() == "0\n");
    }
    SECTION("one that takes or returns something is no initializer")
    {
        harness.files.add("b.wat", R"((module
  (func (export "_initialize") (result i32) unreachable)
  (func (export "count") (result i32) (i32.const 0))))");
        CHECK(harness.run("b.wat", "count") == ExitCode::Success);
        CHECK(harness.output.str() == "0\n");
    }
    SECTION("its trap ends the run as the export's does")
    {
        harness.files.add("b.wat", R"((module
  (func (export "_initialize") unreachable)
  (func (export "count") (result i32) (i32.const 0))))");
        CHECK(harness.run("b.wat", "count") == ExitCode::Trapped);
        CHECK(harness.diagnostics.str() == "b.wat: trap: unreachable\n");
        CHECK(harness.output.str().empty());
    }
}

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
    // Nothing was compiled, so nothing was sealed, and not even the key was made.
    CHECK(harness.writes() == 0);
    CHECK_FALSE(harness.exists("home/user/.config/isoline"));
    CHECK_FALSE(harness.exists("home/user/.cache/isoline"));
}

TEST_CASE("Run.refusesWhatItCannotRun")
{
    auto harness = Harness {};
    SECTION("a component given --invoke, which runs its wasi:cli/run (P14a)")
    {
        harness.files.add("a.wat", "(component)");
        CHECK(harness.run("a.wat", "run") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str()
              == "a.wat: error: a component runs its wasi:cli/run export; --invoke names a core module's "
                 "export\n");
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

namespace
{

/// The default per-user cache and key directories of a harness, as the model names them.
constexpr auto KeyDirectory = std::string_view { "home/user/.config" };
constexpr auto CacheDirectory = std::string_view { "home/user/.cache" };

/// Runs `aot` on the adder in @p harness, whose files then hold `app.isoline`.
void makeObject(Harness& harness)
{
    harness.files.files["add.wasm"] =
        *isoline::text::compileText(Adder, TextLimits {}, isoline::text::CoreForms);
    REQUIRE(harness.aot("add.wasm") == ExitCode::Success);
}

} // namespace

TEST_CASE("Run.noCacheTouchesNothing")
{
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    harness.options.emplace_back(VerbOption::NoCache, "1");
    CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
    CHECK(harness.output.str() == "55\n");
    CHECK(harness.diagnostics.str().empty());
    CHECK_FALSE(harness.exists(std::string { KeyDirectory } + "/isoline"));
    CHECK_FALSE(harness.exists(std::string { CacheDirectory } + "/isoline"));
    CHECK(harness.writes() == 0);
}

TEST_CASE("Run.interpreterEngineSkipsTheCache")
{
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    CHECK(harness.run("a.wat", "fib", { "10" }, "interpreter") == ExitCode::Success);
    CHECK(harness.output.str() == "55\n");
    CHECK(harness.diagnostics.str().empty());
    CHECK_FALSE(harness.exists(std::string { KeyDirectory } + "/isoline"));
    CHECK_FALSE(harness.exists(std::string { CacheDirectory } + "/isoline"));
    CHECK(harness.tool.interception.installs() == 0);
}

TEST_CASE("Run.aHostWithoutCompiledCodeTouchesNeitherKeyNorCache")
{
    // The probe names one x86-64 and one arm64 feature: no host has both, so the compiled engine is refused
    // here, and the load says so before a key or a cache directory is made.
    auto const both = isoline::compiler::machine::CpuFeatures {}
                          .with(isoline::compiler::machine::CpuFeature::Sse41)
                          .with(isoline::compiler::machine::CpuFeature::Cssc);
    auto harness = Harness { Overrides { .cpu = both } };
    harness.files.add("a.wat", Arithmetic);
    CHECK(harness.run("a.wat", "fib", { "10" }, "compiled") == ExitCode::InputRefused);
    CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::ContainsSubstring("the engine cannot run here"));
    CHECK(harness.output.str().empty());
    CHECK_FALSE(harness.exists(std::string { KeyDirectory } + "/isoline"));
    CHECK_FALSE(harness.exists(std::string { CacheDirectory } + "/isoline"));
}

TEST_CASE("Run.secondRunHitsTheCache")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code, which is what the cache holds");
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    SECTION("the second run loads what the first stored, and writes nothing")
    {
        CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
        auto const stored = harness.writes();
        CHECK(stored > 0);
        CHECK(harness.entries().size() == 1);
        harness.output.str({});
        CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
        CHECK(harness.output.str() == "55\n");
        CHECK(harness.writes() == stored);
        CHECK(harness.entries().size() == 1);
        CHECK(harness.diagnostics.str().empty());
    }
    SECTION("another engine choice is another entry")
    {
        CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
        harness.options.emplace_back(VerbOption::CpuFeatures, "baseline");
        CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
        CHECK(harness.entries().size()
              == (isoline::compiler::machine::CpuFeatures {}.containsAll(
                      isoline::execution::HostCpuFeatureProbe {}.features())
                      ? 1U
                      : 2U));
    }
    SECTION("--cache-dir moves the entries, not the key")
    {
        // Absolute on the platform's own terms: a drive letter is part of one on Windows.
        harness.options.emplace_back(VerbOption::CacheDirectory,
                                     std::filesystem::path { "/" }.is_absolute() ? "/elsewhere"
                                                                                 : "C:/elsewhere");
        CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
        CHECK(harness.exists("elsewhere"));
        CHECK_FALSE(harness.exists(std::string { CacheDirectory } + "/isoline"));
        CHECK(harness.exists(std::string { KeyDirectory } + "/isoline"));
    }
}

TEST_CASE("Run.tamperedEntryIsRecompiled")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code, which is what the cache holds");
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    REQUIRE(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
    auto const keys = harness.entries();
    REQUIRE(keys.size() == 1);
    auto cache = harness.cache();
    auto first = harness.tool.files.run(cache.storage->read(keys.front(), std::uint64_t { 1 } << 30U));
    REQUIRE((first.has_value() && first->has_value()));
    auto tampered = **first;
    tampered[tampered.size() / 2] ^= std::byte { 0x01 };
    REQUIRE(harness.tool.files.run(cache.storage->write(keys.front(), tampered)).has_value());
    harness.output.str({});
    CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
    CHECK(harness.output.str() == "55\n");
    CHECK(harness.diagnostics.str().empty());
    auto const second = harness.tool.files.run(cache.storage->read(keys.front(), std::uint64_t { 1 } << 30U));
    REQUIRE((second.has_value() && second->has_value()));
    CHECK(**second == **first);
}

TEST_CASE("Run.aHitTheEngineRefusesIsReplaced")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code, which is what the cache holds");
    // An entry that verifies under the key, this build and this module, yet whose payload does not decode:
    // the engine refuses it, and the run takes it for a miss, compiles and replaces it, rather than failing
    // every later run.
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    REQUIRE(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
    auto const keys = harness.entries();
    REQUIRE(keys.size() == 1);
    auto cache = harness.cache();
    auto const good = harness.tool.files.run(cache.storage->read(keys.front(), std::uint64_t { 1 } << 30U));
    REQUIRE((good.has_value() && good->has_value()));
    auto verified = isoline::cache::verifyObject(harness.key(), **good, harness.objects);
    REQUIRE(verified.has_value());
    auto const& view = verified->view();
    auto const refused =
        isoline::cache::sealObject(harness.key(),
                                   isoline::cache::ObjectContents { .source = view.source,
                                                                    .identity = view.identity,
                                                                    .moduleBytes = view.moduleBytes,
                                                                    .payload = std::vector<std::byte>(64) },
                                   harness.objects);
    REQUIRE(harness.tool.files
                .run(cache.storage->write(
                    keys.front(), std::vector<std::byte>(refused.bytes().begin(), refused.bytes().end())))
                .has_value());
    harness.output.str({});
    for ([[maybe_unused]] auto const attempt: std::views::iota(0, 2))
    {
        CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
        CHECK(harness.output.str() == "55\n");
        CHECK(harness.diagnostics.str().empty());
        harness.output.str({});
    }
    auto const replaced =
        harness.tool.files.run(cache.storage->read(keys.front(), std::uint64_t { 1 } << 30U));
    REQUIRE((replaced.has_value() && replaced->has_value()));
    CHECK(**replaced == **good);
}

TEST_CASE("Run.aCacheThatCannotBeUsedCostsOneWarning")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code, which is what the cache holds");
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    SECTION("a store the file system refuses")
    {
        static_cast<void>(harness.key());
        harness.decorated.faults().writeFailure =
            isoline::testing::WriteFailure { .failingWrite = harness.writes() + 1 };
        CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
        CHECK(harness.output.str() == "55\n");
        auto const diagnostics = harness.diagnostics.str();
        INFO(diagnostics);
        CHECK(std::ranges::count(diagnostics, '\n') == 1);
        CHECK_THAT(diagnostics, Catch::Matchers::StartsWith("a.wat: warning: not cached: "));
        CHECK(harness.entries().empty());
    }
    SECTION("no user directories")
    {
        harness.environment.directories = std::nullopt;
        CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
        CHECK(harness.output.str() == "55\n");
        auto const diagnostics = harness.diagnostics.str();
        CHECK(std::ranges::count(diagnostics, '\n') == 1);
        CHECK_THAT(diagnostics, Catch::Matchers::StartsWith("a.wat: warning: running without the cache: "));
    }
    SECTION("a cache directory that cannot be made")
    {
        harness.options.emplace_back(VerbOption::CacheDirectory, "/home/user/.cache/a-file/cache");
        harness.tool.files.model().addFile(modelPath("home/user/.cache/a-file"), {});
        CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
        CHECK(harness.output.str() == "55\n");
        CHECK(std::ranges::count(harness.diagnostics.str(), '\n') == 1);
        CHECK_THAT(harness.diagnostics.str(),
                   Catch::Matchers::ContainsSubstring("warning: running without the cache"));
    }
}

TEST_CASE("Run.aContendedEntryIsNoWarning")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code, which is what the cache holds");
    // Another program holds the damaged entry open, so it can be neither replaced nor removed: the run
    // loads what it compiled, and says nothing, for the entry is another program's to release.
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    REQUIRE(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
    auto const keys = harness.entries();
    REQUIRE(keys.size() == 1);
    auto cache = harness.cache();
    REQUIRE(
        harness.tool.files.run(cache.storage->write(keys.front(), std::vector<std::byte>(64))).has_value());
    auto const hex = isoline::cache::toHex(keys.front());
    auto const path = "isoline/objects/" + hex + ".isoline";
    for (auto const operation:
         { isoline::testing::FailedOperation::RenameAt, isoline::testing::FailedOperation::UnlinkFileAt })
        for ([[maybe_unused]] auto const attempt: std::views::iota(0, 4))
            harness.decorated.faults().failures.push_back(isoline::testing::OperationFailure {
                .operation = operation, .path = path, .code = core::fs::FsErrorCode::Busy });
    harness.output.str({});
    CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
    CHECK(harness.output.str() == "55\n");
    CHECK(harness.diagnostics.str().empty());
    // The entry stayed as the other program left it: nothing replaced it.
    auto const left = harness.tool.files.run(cache.storage->read(keys.front(), std::uint64_t { 1 } << 30U));
    REQUIRE((left.has_value() && left->has_value()));
    CHECK(**left == std::vector<std::byte>(64));
}

TEST_CASE("Run.anObjectTooLargeForTheCacheStillRuns")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code, which is what the cache holds");
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    harness.objects.maxObjectBytes = 512;
    CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::Success);
    CHECK(harness.output.str() == "55\n");
    CHECK(harness.diagnostics.str().empty());
    CHECK(harness.entries().empty());
}

TEST_CASE("Run.refusesWhatTheCacheOptionsGetWrong")
{
    auto harness = Harness {};
    harness.files.add("a.wat", Arithmetic);
    SECTION("--cache-max-bytes below its minimum")
    {
        harness.options.emplace_back(VerbOption::CacheMaxBytes, "0");
    }
    SECTION("--cache-max-bytes that is no number")
    {
        harness.options.emplace_back(VerbOption::CacheMaxBytes, "lots");
    }
    SECTION("--cache-max-bytes with text after the number")
    {
        harness.options.emplace_back(VerbOption::CacheMaxBytes, "1000x");
    }
    SECTION("--cache-dir that names nothing")
    {
        harness.options.emplace_back(VerbOption::CacheDirectory, "");
    }
    CHECK(harness.run("a.wat", "fib", { "10" }) == ExitCode::ToolFailure);
    CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::ContainsSubstring("--cache-"));
    CHECK(harness.output.str().empty());
    CHECK_FALSE(harness.exists(std::string { KeyDirectory } + "/isoline"));
}

TEST_CASE("Run.aRefusedFaultHandlerIsARefusalOfTheEngine")
{
    // Guard pages need the process's one fault handler; where the system refuses it, the run ends with the
    // engine's refusal and says why, before anything is compiled or cached.
    auto error = isoline::platform::InterceptionError::AlreadyIntercepting;
    auto words = std::string_view { "another handler is installed already" };
    SECTION("another handler is installed")
    {
    }
    SECTION("the system refuses the interception")
    {
        error = isoline::platform::InterceptionError::InstallRefused;
        words = "the system refused the interception";
    }
    // Where no backend generates code for the host, the handler is refused for that before the system is
    // asked.
    if (isoline::compiler::machine::targetRowOf(isoline::HostArchitecture) == nullptr)
        words = "no backend generates code for this host";
    auto refusing = isoline::platform::testing::FakeFaultInterception { error };
    auto provider =
        isoline::cli::FaultHandlerProvider { isoline::execution::FaultHandlerConfig {}, refusing };
    auto harness = Harness { Overrides { .faultHandlers = &provider } };
    harness.files.add("a.wat", Arithmetic);
    harness.options.emplace_back(VerbOption::Bounds, "guard-pages");
    CHECK(harness.run("a.wat", "fib", { "10" }, "compiled") == ExitCode::InputRefused);
    CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::ContainsSubstring(std::string { words }));
    CHECK(harness.output.str().empty());
    CHECK_FALSE(harness.exists(std::string { CacheDirectory } + "/isoline"));
}

TEST_CASE("Run.runsAVerifiedObject")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code");
    auto harness = Harness {};
    makeObject(harness);
    harness.options.clear();
    CHECK(harness.run("app.isoline", "add", { "2", "3" }) == ExitCode::Success);
    CHECK(harness.output.str() == "5\n");
    CHECK(harness.diagnostics.str().empty());
    SECTION("an object is run whatever it is called")
    {
        harness.files.files["app.bin"] = harness.files.files.at("app.isoline");
        harness.output.str({});
        CHECK(harness.run("app.bin", "add", { "20", "22" }) == ExitCode::Success);
        CHECK(harness.output.str() == "42\n");
    }
    SECTION("options that agree with the object are accepted")
    {
        harness.options.emplace_back(VerbOption::Engine, "compiled");
        harness.options.emplace_back(VerbOption::Mode, "production");
        harness.output.str({});
        CHECK(harness.run("app.isoline", "add", { "1", "1" }) == ExitCode::Success);
        CHECK(harness.output.str() == "2\n");
    }
}

TEST_CASE("Run.anObjectIsHeldToTheObjectLimit")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code");
    auto harness = Harness {};
    makeObject(harness);
    auto const size = harness.files.files.at("app.isoline").size();
    harness.objects.maxObjectBytes = size - 1;
    CHECK(harness.run("app.isoline", "add", { "2", "3" }) == ExitCode::InputRefused);
    CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::ContainsSubstring("larger than the limit"));
    harness.objects.maxObjectBytes = size;
    harness.diagnostics.str({});
    CHECK(harness.run("app.isoline", "add", { "2", "3" }) == ExitCode::Success);
}

TEST_CASE("Run.aDamagedObjectIsRefused")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code");
    auto harness = Harness {};
    makeObject(harness);
    auto& object = harness.files.files.at("app.isoline");
    SECTION("a flipped byte")
    {
        object[object.size() - 1] ^= std::byte { 1 };
    }
    SECTION("a truncated object")
    {
        object.resize(object.size() / 2);
    }
    SECTION("only the magic")
    {
        object.resize(8);
    }
    CHECK(harness.run("app.isoline", "add", { "2", "3" }) == ExitCode::InputRefused);
    CHECK_THAT(
        harness.diagnostics.str(),
        Catch::Matchers::ContainsSubstring("damaged or not an isoline object; recompile it from the .wasm"));
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.foreignObjectIsRefused")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code");
    // Another key holder's object: its keys come from other bytes.
    auto maker = Harness {};
    auto discarded = std::array<std::byte, 64> {};
    maker.tool.random.fill(discarded);
    maker.files.files["add.wasm"] =
        *isoline::text::compileText(Adder, TextLimits {}, isoline::text::CoreForms);
    REQUIRE(maker.aot("add.wasm") == ExitCode::Success);
    auto harness = Harness {};
    harness.files.files["app.isoline"] = maker.files.files.at("app.isoline");
    CHECK(harness.run("app.isoline", "add", { "2", "3" }) == ExitCode::InputRefused);
    CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::ContainsSubstring("made with another key"));
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.objectKeyFailureIsAToolFailure")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code");
    auto harness = Harness {};
    makeObject(harness);
    harness.tool.files.makeOwnerOnly(modelPath("home/user/.config/isoline/cache.key"), 0644);
    CHECK(harness.run("app.isoline", "add", { "2", "3" }) == ExitCode::ToolFailure);
    CHECK_THAT(harness.diagnostics.str(),
               Catch::Matchers::ContainsSubstring("cache.key")
                   && Catch::Matchers::ContainsSubstring("readable or writable by others"));
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.objectFromANewerCpuIsRefused")
{
    // The object was compiled for a CPU with SSE4.1 and POPCNT; this one has neither. Refused as a value,
    // naming what is missing, before any engine is constructed.
    auto const fake = isoline::compiler::machine::CpuFeatures {}
                          .with(isoline::compiler::machine::CpuFeature::Sse41)
                          .with(isoline::compiler::machine::CpuFeature::Popcnt);
    if (isoline::HostArchitecture != isoline::compiler::machine::Architecture::X64
        || !isoline::execution::HostCpuFeatureProbe {}.features().containsAll(fake) || !compiledRuns())
        SKIP("needs an x86-64 host that runs compiled code and has SSE4.1 and POPCNT");
    auto maker = Harness { Overrides { .cpu = fake } };
    makeObject(maker);
    auto harness = Harness { Overrides { .cpu = isoline::compiler::machine::CpuFeatures {} } };
    harness.files.files["app.isoline"] = maker.files.files.at("app.isoline");
    CHECK(harness.run("app.isoline", "add", { "2", "3" }) == ExitCode::InputRefused);
    CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::ContainsSubstring("POPCNT"));
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.anObjectThisHostCannotHonourIsRefused")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code");
    // Sealed under this tool's own key, so that it verifies and only its identity is refused: the identity of
    // another architecture, and a guard layout of 4 KiB pages on a host of 64 KiB ones.
    auto maker = Harness {};
    makeObject(maker);
    auto const key = maker.key();
    auto verified = isoline::cache::verifyObject(key, maker.files.files.at("app.isoline"), maker.objects);
    REQUIRE(verified.has_value());
    auto const& view = verified->view();
    auto identity = view.identity;
    auto page = FixedPageSizeProbe { 4096 };
    auto reason = isoline::api::PrecompiledRefusal::WrongTarget;
    SECTION("another architecture")
    {
        identity.target.architecture =
            isoline::HostArchitecture == isoline::compiler::machine::Architecture::X64
                ? isoline::compiler::machine::Architecture::Arm64
                : isoline::compiler::machine::Architecture::X64;
        // Its CPU features are another architecture's: none of this one's, as an identity that decodes has.
        identity.target.features = isoline::compiler::machine::CpuFeatures {};
    }
    SECTION("a guard that is no whole number of pages")
    {
        identity.guardLayout =
            isoline::runtime::MemoryLayout { .reservationBytes = std::uint64_t { 1 } << 32U,
                                             .guardBytes = (std::uint64_t { 32 } << 20U) + 4096 };
        page = FixedPageSizeProbe { std::uint64_t { 64 } << 10U };
        reason = isoline::api::PrecompiledRefusal::UnalignedGuard;
    }
    auto const sealed = isoline::cache::sealObject(
        key,
        isoline::cache::ObjectContents {
            .source = view.source,
            .identity = identity,
            .moduleBytes = view.moduleBytes,
            .payload = std::vector<std::byte>(view.payload.begin(), view.payload.end()) },
        maker.objects);
    auto harness = Harness { Overrides { .pageSize = &page } };
    harness.files.files["app.isoline"] = std::vector<std::byte>(sealed.bytes().begin(), sealed.bytes().end());
    // The same key: the harness's random starts at the maker's seed.
    CHECK(harness.run("app.isoline", "add", { "2", "3" }) == ExitCode::InputRefused);
    INFO(harness.diagnostics.str());
    CHECK_THAT(
        harness.diagnostics.str(),
        Catch::Matchers::ContainsSubstring(std::string { isoline::api::precompiledRefusalRow(reason).text }));
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.anObjectOfAnotherBuildIsRefused")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code");
    // The per-user key outlives an upgrade of isoline, so an object an older build made verifies under it and
    // is refused by the engine's own re-check of the build, naming it. A payload that does not decode, sealed
    // by this build, is refused too: the engine, not the seal, vouches for the code.
    auto maker = Harness {};
    makeObject(maker);
    auto const key = maker.key();
    auto verified = isoline::cache::verifyObject(key, maker.files.files.at("app.isoline"), maker.objects);
    REQUIRE(verified.has_value());
    auto const& view = verified->view();
    auto contents = isoline::cache::ObjectContents { .source = view.source,
                                                     .identity = view.identity,
                                                     .moduleBytes = view.moduleBytes,
                                                     .payload = std::vector<std::byte>(view.payload.begin(),
                                                                                       view.payload.end()) };
    auto reason = isoline::api::PrecompiledRefusal::WrongBuild;
    auto build = isoline::cache::buildIdentity();
    SECTION("sealed by another build")
    {
        build.value[0] ^= std::byte { 1 };
    }
    SECTION("a payload that does not decode")
    {
        contents.payload = std::vector<std::byte>(64);
        reason = isoline::api::PrecompiledRefusal::PayloadMalformed;
    }
    auto const sealed = isoline::cache::testing::sealObjectWithBuild(key, std::move(contents), build);
    auto harness = Harness {};
    harness.files.files["app.isoline"] = std::vector<std::byte>(sealed.bytes().begin(), sealed.bytes().end());
    // The same key: the harness's random starts at the maker's seed.
    CHECK(harness.run("app.isoline", "add", { "2", "3" }) == ExitCode::InputRefused);
    INFO(harness.diagnostics.str());
    CHECK_THAT(
        harness.diagnostics.str(),
        Catch::Matchers::ContainsSubstring(std::string { isoline::api::precompiledRefusalRow(reason).text }));
    CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::EndsWith("; recompile it from the .wasm\n"));
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.anObjectThatImportsIsRefusedAsItsBinaryIs")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code");
    // `aot` seals any module, so the refusal of imports is the run's: the same exit status and words as the
    // binary of the same module gets, though the module is decoded by the load already.
    auto harness = Harness {};
    auto const source =
        std::string_view { R"wat((module (import "env" "f" (func)) (func (export "_start"))))wat" };
    harness.files.files["imp.wasm"] =
        *isoline::text::compileText(source, TextLimits {}, isoline::text::CoreForms);
    REQUIRE(harness.aot("imp.wasm") == ExitCode::Success);
    constexpr auto Words =
        std::string_view { "error: core modules run without host imports; import `env.f` is not provided\n" };
    CHECK(harness.run("app.isoline") == ExitCode::InputRefused);
    CHECK(harness.diagnostics.str() == std::format("app.isoline: {}", Words));
    CHECK(harness.output.str().empty());
    harness.diagnostics.str({});
    CHECK(harness.run("imp.wasm") == ExitCode::InputRefused);
    CHECK(harness.diagnostics.str() == std::format("imp.wasm: {}", Words));
}

TEST_CASE("Run.conflictingFlagsForAnObject")
{
    if (!compiledRuns())
        SKIP("this host runs no compiled code");
    isoline::execution::testing::requireGuardPageCode();
    auto harness = Harness {};
    harness.files.files["add.wasm"] =
        *isoline::text::compileText(Adder, TextLimits {}, isoline::text::CoreForms);
    harness.options.emplace_back(VerbOption::Bounds, "guard-pages");
    REQUIRE(harness.aot("add.wasm") == ExitCode::Success);
    harness.options.clear();
    harness.options.emplace_back(VerbOption::Bounds, "explicit");
    CHECK(harness.run("app.isoline", "add", { "2", "3" }) == ExitCode::ToolFailure);
    CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::ContainsSubstring("--bounds"));
    CHECK(harness.output.str().empty());
}

TEST_CASE("Run.guardPagesTrapsOutOfBounds", "[guardpages]")
{
    isoline::execution::testing::requireGuardPageCode();
    // The system's own fault interception: a stray load faults on a guard page and ends as a trap.
    auto provider = isoline::cli::FaultHandlerProvider { isoline::execution::FaultHandlerConfig {},
                                                         isoline::platform::systemFaultInterception() };
    auto harness = Harness { Overrides { .faultHandlers = &provider } };
    harness.files.add("a.wat", Arithmetic);
    harness.options.emplace_back(VerbOption::Bounds, "guard-pages");
    harness.options.emplace_back(VerbOption::NoCache, "1");
    auto const& stack = *harness.tool.alternateStack;
    CHECK(harness.run("a.wat", "load", { "65536" }, "compiled") == ExitCode::Trapped);
    CHECK(harness.diagnostics.str() == "a.wat: trap: out of bounds memory access\n");
    // The loop thread was prepared with an alternate signal stack, which the end of the run gave back.
    CHECK(stack.installs == 1);
    CHECK(stack.disables == 1);
    harness.diagnostics.str({});
    CHECK(harness.run("a.wat", "fib", { "10" }, "compiled") == ExitCode::Success);
    CHECK(harness.output.str() == "55\n");
    CHECK(stack.installs == 2);
    CHECK(stack.disables == 2);
}

TEST_CASE("Run.aThreadThatCannotBePreparedIsARefusalOfTheEngine", "[guardpages]")
{
    isoline::execution::testing::requireGuardPageCode();
    // Guard mode prepares the calling thread with an alternate signal stack; the system refusing it ends the
    // run before the guest is called.
    auto harness = Harness {};
    harness.tool.alternateStack->refusal = EPERM;
    harness.files.add("a.wat", Arithmetic);
    harness.options.emplace_back(VerbOption::Bounds, "guard-pages");
    harness.options.emplace_back(VerbOption::NoCache, "1");
    CHECK(harness.run("a.wat", "fib", { "10" }, "compiled") == ExitCode::InputRefused);
    CHECK_THAT(harness.diagnostics.str(),
               Catch::Matchers::ContainsSubstring("this thread cannot be prepared"));
    CHECK(harness.output.str().empty());
    CHECK(harness.tool.alternateStack->installs == 1);
}
