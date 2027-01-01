// SPDX-License-Identifier: Apache-2.0
// `run` and `serve` for components (P14a Task 17, P14b Task 15) where the tool's processes cannot reach: a
// host without the loop or the termination requests the composition root always gives, and the wording of
// every refused WASI setup and instantiation.
#include <core/net/EventLoop.hpp>
#include <core/net/PlatformLoop.hpp>
#include <core/net/TerminationRequests.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/api/Store.hpp>
#include <isoline/cli/ComponentSupport.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>
#include <isoline/cli/testing/ThreadedComponents.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/cli/testing/ToolWorld.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/wasi/WasiContext.hpp>

using Catch::Matchers::ContainsSubstring;
using isoline::cli::ExitCode;
using isoline::cli::Refusal;
using isoline::cli::VerbArguments;
using isoline::cli::VerbContext;
using isoline::cli::VerbOption;
using isoline::cli::testing::MemoryFiles;
using isoline::cli::testing::ToolWorld;

namespace
{

/// A component with nothing in it: enough for a verb to reach what it asks of the host.
constexpr auto EmptyComponent = std::string_view { "(component)" };

/// A verb's world: in-memory files, the fixture's environment, and what the verb printed.
struct VerbWorld
{
    MemoryFiles files;
    std::ostringstream output;
    std::ostringstream diagnostics;
    isoline::cli::testing::ToolEnvironmentFixture tool {};
    isoline::text::TextLimits limits {};

    /// @return The context a verb runs with.
    [[nodiscard]] VerbContext context()
    {
        return VerbContext { .files = files,
                             .output = output,
                             .diagnostics = diagnostics,
                             .environment = tool.environment,
                             .features = isoline::cli::FeatureChoice::All,
                             .limits = limits,
                             .objects = {} };
    }

    /// Runs `isoline @p verb c.wat`, the empty component.
    [[nodiscard]] ExitCode run(auto verb)
    {
        files.add("c.wat", EmptyComponent);
        return tool.files.run(
            verb(context(), VerbArguments { .input = "c.wat", .options = {}, .trailing = {} }));
    }
};

/// What a termination-requests factory refusing with @p Error answers.
template <core::net::TerminationSetupError Error>
std::expected<std::unique_ptr<core::net::ITerminationRequests>, core::net::TerminationSetupError>
refusedTermination(core::net::EventLoop& /*loop*/)
{
    return std::unexpected { Error };
}

/// The key directory a setup failure names: a path, no descriptors.
[[nodiscard]] isoline::cli::ToolKeyDirectory keyDirectoryAt(std::filesystem::path path)
{
    return isoline::cli::ToolKeyDirectory {
        .base = nullptr, .owned = nullptr, .handle = nullptr, .path = std::move(path)
    };
}

} // namespace

TEST_CASE("ComponentVerbs.runRefusesWithoutALoop")
{
    auto world = VerbWorld {};
    CHECK(world.run(&isoline::cli::runVerb) == ExitCode::ToolFailure);
    CHECK_THAT(world.diagnostics.str(), ContainsSubstring("internal error: no event loop"));
}

TEST_CASE("ComponentVerbs.runRefusesAVariableWithoutAName")
{
    auto loop = core::net::PlatformLoop {};
    auto world = VerbWorld {};
    world.tool.environment.loop = &loop;
    CHECK(world.run([](VerbContext const& context, VerbArguments arguments) {
        arguments.repeated[static_cast<std::size_t>(isoline::cli::VerbOption::Environment)] = { "=x" };
        return isoline::cli::runVerb(context, std::move(arguments));
    }) == ExitCode::ToolFailure);
    CHECK(world.diagnostics.str() == "c.wat: error: '=x' names no variable (--env)\n");
}

TEST_CASE("ComponentVerbs.serveRefusesWithoutALoop")
{
    auto world = VerbWorld {};
    CHECK(world.run(&isoline::cli::serveVerb) == ExitCode::ToolFailure);
    CHECK_THAT(world.diagnostics.str(), ContainsSubstring("no event loop or termination requests"));
}

TEST_CASE("ComponentVerbs.serveRefusesWhatTheTerminationRequestsRefuse")
{
    struct Row
    {
        isoline::cli::TerminationRequestsFactory factory;
        std::string_view words;
    };
    for (auto const& [factory, words]:
         { Row { &refusedTermination<core::net::TerminationSetupError::AlreadyHandled>,
                 "another handler holds SIGINT or SIGTERM" },
           Row { &refusedTermination<core::net::TerminationSetupError::SystemError>,
                 "the system refused the handler" } })
    {
        auto loop = core::net::PlatformLoop {};
        auto world = VerbWorld {};
        world.tool.environment.loop = &loop;
        world.tool.environment.terminationRequests = factory;
        CHECK(world.run(&isoline::cli::serveVerb) == ExitCode::ToolFailure);
        CHECK_THAT(world.diagnostics.str(), ContainsSubstring("cannot receive termination requests"));
        CHECK_THAT(world.diagnostics.str(), ContainsSubstring(std::string { words }));
    }
}

TEST_CASE("ComponentVerbs.setupFailureRows")
{
    namespace wasi = isoline::wasi;
    struct Row
    {
        wasi::WasiSetupFailure failure;
        Refusal refusal;
    };
    auto const key = keyDirectoryAt("/home/user/.config/isoline");
    for (auto const& [failure, refusal]:
         { Row { wasi::WasiSetupFailure::TooManyPreopens, Refusal::CommandLine },
           Row { wasi::WasiSetupFailure::ArgumentsTooLarge, Refusal::CommandLine },
           Row { wasi::WasiSetupFailure::EnvironmentTooLarge, Refusal::CommandLine },
           Row { wasi::WasiSetupFailure::StandardStreamsFailed, Refusal::HostFailure },
           Row { wasi::WasiSetupFailure::FileSystemFailed, Refusal::HostFailure } })
    {
        auto const refused = isoline::cli::setupFailure(
            wasi::WasiSetupError { .failure = failure, .subject = "the subject" }, "c.wat", key);
        CHECK(refused.refusal == refusal);
        CHECK_THAT(refused.message, ContainsSubstring("c.wat: error: "));
        CHECK_THAT(refused.message, ContainsSubstring(std::string { wasi::messageOf(failure) }));
        CHECK_THAT(refused.message, ContainsSubstring("the subject"));
    }
}

TEST_CASE("ComponentVerbs.instantiateRefusalRows")
{
    namespace api = isoline::component::api;
    namespace runtime = isoline::component::runtime;
    struct Row
    {
        api::InstantiateComponentError error;
        Refusal refusal;
        std::string_view words;
    };
    // An array, whose rows are made in place: a vector copies them out of its initializer list, and GCC 14's
    // optimizer takes the copy of the nested error variants for a read of uninitialized memory.
    auto const rows = std::array {
        Row { api::UnsatisfiedImport { .name = "wasi:nonesuch/types" },
              Refusal::ImportsUnprovided,
              "unsatisfied import `wasi:nonesuch/types`" },
        Row { api::ImportTypeMismatch { .name = "wasi:cli/stdout", .detail = "expected a func" },
              Refusal::ImportsUnprovided,
              "import `wasi:cli/stdout` is not of the type this build provides: expected a func" },
        Row { runtime::InstantiationFailure {
                  .kind = runtime::InstantiationFailureKind::Trap,
                  .detail =
                      isoline::component::canonical::Trap {
                          .code = isoline::component::canonical::TrapCode::InvalidChar,
                          .arguments = { "0x110000" } } },
              Refusal::Trapped,
              "c.wat: trap: invalid `char` bit pattern 0x110000" },
        Row {
            runtime::InstantiationFailure { .kind = runtime::InstantiationFailureKind::HostMemoryExhausted },
            Refusal::OutOfMemory,
            "c.wat: error: out of memory" },
        Row { runtime::InstantiationFailure { .kind = runtime::InstantiationFailureKind::LimitExceeded },
              Refusal::EngineRefused,
              "the component cannot be instantiated" },
        Row { runtime::InstantiationFailure {
                  .kind = runtime::InstantiationFailureKind::CoreInstantiation,
                  .detail = isoline::api::InstantiateError { isoline::api::LimitExceeded {
                      isoline::api::Limit::InstanceBytes } } },
              Refusal::EngineRefused,
              "the component cannot be instantiated: instance bytes limit exceeded" },
        Row { runtime::InstantiationFailure { .kind = runtime::InstantiationFailureKind::CoreDefinition,
                                              .detail =
                                                  isoline::api::DefineError { isoline::api::LimitExceeded {
                                                      isoline::api::Limit::Functions } } },
              Refusal::EngineRefused,
              "the component cannot be instantiated: functions limit exceeded" },
        Row { isoline::api::EngineMismatch {},
              Refusal::InternalError,
              "internal error: the instantiation was refused" },
        Row { api::ForeignInstance { .name = "elsewhere" },
              Refusal::InternalError,
              "internal error: the instantiation was refused" },
    };
    for (auto const& [error, refusal, words]: rows)
    {
        auto const refused = isoline::cli::instantiateRefusal(error, "c.wat");
        CHECK(refused.refusal == refusal);
        CHECK_THAT(refused.message, ContainsSubstring(std::string { words }));
    }
}

TEST_CASE("ComponentVerbs.runTakesAComponentWithThreads")
{
    struct Row
    {
        std::string_view name;
        std::string_view functions;
        ExitCode code;
        std::string_view words; ///< What standard error holds; empty: nothing.
    };
    for (auto const* const engine: { "interpreter", "compiled" })
    {
        // Where no compiled code runs, the interpreter's rows alone.
        if (engine == std::string_view { "compiled" } && !isoline::execution::hostRunsCompiledCode())
            continue;
        for (auto const& row:
             { Row { "a thread records", isoline::cli::testing::RecordingThread, ExitCode::Success, "" },
               Row { "threads suspend and are resumed",
                     isoline::cli::testing::SuspendingThreads,
                     ExitCode::Success,
                     "" },
               Row { "a thread is cut short by the result",
                     isoline::cli::testing::ThreadCutShort,
                     ExitCode::Success,
                     "" },
               Row { "the second thread traps",
                     isoline::cli::testing::TrappingThread,
                     ExitCode::Trapped,
                     "t.wat: trap: " } })
        {
            CAPTURE(engine, row.name);
            auto world = ToolWorld {};
            world.files.add("t.wat", isoline::cli::testing::threadedCommand(row.functions));
            auto arguments = VerbArguments { .input = "t.wat", .options = {}, .trailing = {} };
            arguments.options[static_cast<std::size_t>(VerbOption::Engine)] = engine;
            auto const code = world.runtime.run(isoline::cli::runVerb(world.context(), std::move(arguments)));
            CHECK(code == row.code);
            if (row.words.empty())
                CHECK(world.diagnostics.str().empty());
            else
            {
                CHECK_THAT(world.diagnostics.str(), ContainsSubstring(std::string { row.words }));
                CHECK_THAT(world.diagnostics.str(), ContainsSubstring("unreachable"));
            }
        }
    }
}
