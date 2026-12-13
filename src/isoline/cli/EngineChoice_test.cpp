// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>

#include <isoline/Features.hpp>
#include <isoline/HostTarget.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/FaultHandlers.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/cli/EngineChoice.hpp>
#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::cli::EngineChoiceNames;
using isoline::cli::engineConfigFrom;
using isoline::cli::engineOf;
using isoline::cli::FeatureChoice;
using isoline::cli::featuresOf;
using isoline::cli::VerbArguments;
using isoline::cli::VerbOption;
using isoline::text::TextLimits;

namespace api = isoline::api;

namespace
{

/// The arguments of a verb given `--engine @p engine`, or no `--engine` for an empty one.
VerbArguments withEngine(std::string_view engine)
{
    auto arguments = VerbArguments { .input = "a.wasm", .options = {}, .trailing = {} };
    if (!engine.empty())
        arguments.options[static_cast<std::size_t>(VerbOption::Engine)] = std::string { engine };
    return arguments;
}

/// A CPU with exactly SSE4.1 and POPCNT, standing in for the running one.
isoline::compiler::machine::CpuFeatures fakeCpu()
{
    return isoline::compiler::machine::CpuFeatures {}
        .with(isoline::compiler::machine::CpuFeature::Sse41)
        .with(isoline::compiler::machine::CpuFeature::Popcnt);
}

/// A fault-handler provider that answers every request with one refusal.
class RefusingProvider final: public api::IFaultHandlerProvider
{
  public:
    /// @param error What every request is refused with.
    explicit RefusingProvider(isoline::execution::FaultHandlerError error) noexcept: _error { error } {}

    [[nodiscard]] api::FaultHandlerResult handler() override { return std::unexpected { _error }; }

  private:
    isoline::execution::FaultHandlerError _error; ///< The refusal.
};

/// A page size given.
class FixedPageSizeProbe final: public isoline::execution::IPageSizeProbe
{
  public:
    /// @param bytes What the probe reports.
    explicit FixedPageSizeProbe(std::uint64_t bytes) noexcept: _bytes { bytes } {}

    [[nodiscard]] std::uint64_t pageSize() const noexcept override { return _bytes; }

  private:
    std::uint64_t _bytes; ///< What it reports.
};

/// @p fixture's environment, with the provider and the page-size probe given.
/// @param fixture The fixture.
/// @param provider The fault-handler provider.
/// @param pages The page-size probe.
/// @return The environment, borrowing all three.
isoline::cli::ToolEnvironment environmentOf(isoline::cli::testing::ToolEnvironmentFixture& fixture,
                                            api::IFaultHandlerProvider& provider,
                                            isoline::execution::IPageSizeProbe const& pages)
{
    return isoline::cli::ToolEnvironment { .fileSystem = fixture.environment.fileSystem,
                                           .random = fixture.environment.random,
                                           .clock = fixture.environment.clock,
                                           .cpuProbe = fixture.cpuProbe,
                                           .pageSizeProbe = pages,
                                           .faultHandlers = provider,
                                           .alternateStack = fixture.alternateStack,
                                           .directories = std::nullopt,
                                           .workingDirectory = std::nullopt };
}

/// @p arguments with @p option set to @p value.
VerbArguments with(VerbArguments arguments, VerbOption option, std::string_view value)
{
    arguments.options[static_cast<std::size_t>(option)] = std::string { value };
    return arguments;
}

/// Whether a backend generates code for this host: where none does, the fault handler guard pages need
/// cannot be installed (execution::FaultHandlerError::NoHostTarget), so the compiled engine is refused them.
bool hostGeneratesCode()
{
    return isoline::compiler::machine::targetRowOf(isoline::HostArchitecture) != nullptr;
}

} // namespace

TEST_CASE("EngineChoice.namesAreTheEngines")
{
    // Every --engine value is an engine's name, as the API spells it, so engineOf() reads each.
    for (auto const name: EngineChoiceNames)
    {
        INFO(name);
        auto const engine = api::parseExecutionEngine(name);
        REQUIRE(engine.has_value());
        CHECK(api::executionEngineName(*engine) == name);
        CHECK(engineOf(withEngine(name)) == *engine);
    }
}

TEST_CASE("EngineChoice.defaultsToTheBestEngine")
{
    CHECK(engineOf(withEngine({})) == api::bestExecutionEngine().engine);
}

TEST_CASE("EngineChoice.configuresTheEngine")
{
    auto fixture = isoline::cli::testing::ToolEnvironmentFixture {};
    auto const& probe = fixture.cpuProbe;
    auto const limits = TextLimits { .maxSourceBytes = 1024, .maxModuleBytes = 512 };
    SECTION("an interpreter takes the features as chosen, and no CPU features")
    {
        auto const choice =
            engineConfigFrom(withEngine("interpreter"), FeatureChoice::All, limits, fixture.environment);
        REQUIRE(choice.has_value());
        auto const& config = choice->config;
        CHECK(config.engine == api::ExecutionEngine::Interpreter);
        CHECK(config.features == featuresOf(FeatureChoice::All));
        CHECK_FALSE(config.cpuFeatures.has_value());
        CHECK(config.load.maxModuleBytes == 512);
    }
    SECTION("the compiled engine takes the compiled part of the features, and the probe's CPU features")
    {
        auto const choice =
            engineConfigFrom(withEngine("compiled"), FeatureChoice::All, limits, fixture.environment);
        REQUIRE(choice.has_value());
        auto const& config = choice->config;
        CHECK(config.engine == api::ExecutionEngine::Compiled);
        CHECK(isoline::compiler::compiledFeatures().includes(config.features));
        CHECK(featuresOf(FeatureChoice::All).includes(config.features));
        CHECK(config.features.checkPrerequisites().has_value());
        CHECK(config.cpuFeatures == probe.features());
    }
    SECTION("the compiled part of WebAssembly 3.0 lies within it")
    {
        auto const choice =
            engineConfigFrom(withEngine("compiled"), FeatureChoice::Wasm3, limits, fixture.environment);
        REQUIRE(choice.has_value());
        auto const& config = choice->config;
        CHECK(featuresOf(FeatureChoice::Wasm3).includes(config.features));
        CHECK(isoline::compiler::compiledFeatures().includes(config.features));
    }
}

TEST_CASE("EngineChoice.identityMatchesTheEngine")
{
    // Every option combination: the identity of the inputs is the identity of the engine built from the
    // config. The CPU is a fixed one, so that native and baseline differ on every host.
    auto fixture = isoline::cli::testing::ToolEnvironmentFixture { fakeCpu() };
    for (auto const engine: EngineChoiceNames)
        for (auto const mode: isoline::cli::ModeChoiceNames)
            for (auto const cpu: isoline::cli::CpuFeatureChoiceNames)
                for (auto const bounds: isoline::cli::BoundsChoiceNames)
                {
                    INFO(engine << ' ' << mode << ' ' << cpu << ' ' << bounds);
                    auto arguments = with(withEngine(engine), VerbOption::Mode, mode);
                    arguments = with(std::move(arguments), VerbOption::CpuFeatures, cpu);
                    arguments = with(std::move(arguments), VerbOption::Bounds, bounds);
                    auto const choice =
                        engineConfigFrom(arguments, FeatureChoice::All, TextLimits {}, fixture.environment);
                    if (bounds == "guard-pages" && engine != "compiled")
                    {
                        REQUIRE_FALSE(choice.has_value());
                        CHECK(choice.error().refusal == isoline::cli::Refusal::CommandLine);
                        continue;
                    }
                    if (bounds == "guard-pages" && !hostGeneratesCode())
                    {
                        REQUIRE_FALSE(choice.has_value());
                        CHECK(choice.error().refusal == isoline::cli::Refusal::EngineRefused);
                        continue;
                    }
                    // The fixture's handler installs where a backend generates code for the host; only guard
                    // pages on a non-compiled engine are refused.
                    REQUIRE(choice.has_value());
                    CHECK(api::identityOf(choice->inputs) == choice->config.identity());
                    CHECK(choice->config.mode
                          == (mode == "deterministic" ? api::ExecutionMode::Deterministic
                                                      : api::ExecutionMode::Production));
                    if (engine == "compiled")
                        CHECK(choice->inputs.target.features
                              == (cpu == "baseline" ? isoline::compiler::machine::CpuFeatures {}
                                                    : fixture.cpuProbe.features()));
                }
}

TEST_CASE("EngineChoice.guardPagesUseTheHostRowAndOneHandler")
{
    auto fixture = isoline::cli::testing::ToolEnvironmentFixture {};
    auto const guard = with(withEngine("compiled"), VerbOption::Bounds, "guard-pages");
    SECTION("explicit bounds never ask for the handler")
    {
        auto const choice =
            engineConfigFrom(withEngine("compiled"), FeatureChoice::All, TextLimits {}, fixture.environment);
        REQUIRE(choice.has_value());
        CHECK_FALSE(choice->config.guardPages.has_value());
        CHECK_FALSE(choice->inputs.guardLayout.has_value());
        CHECK(fixture.interception.installs() == 0);
    }
    SECTION("guard pages lay memories out by the host row, with the process's one handler")
    {
        if (!hostGeneratesCode())
            SKIP("no backend generates code for this host, so it has no fault handler and no host row");
        auto const first = engineConfigFrom(guard, FeatureChoice::All, TextLimits {}, fixture.environment);
        auto const second = engineConfigFrom(guard, FeatureChoice::All, TextLimits {}, fixture.environment);
        REQUIRE(first.has_value());
        REQUIRE(second.has_value());
        auto const expected = isoline::runtime::layoutOf(isoline::api::hostLayoutRow(),
                                                         first->config.store.maxMemoryBytes,
                                                         fixture.pageSizeProbe.pageSize());
        REQUIRE(first->config.guardPages.has_value());
        CHECK(first->config.guardPages->layout == expected);
        CHECK(first->inputs.guardLayout == expected);
        CHECK(first->config.guardPages->faultHandler == second->config.guardPages->faultHandler);
        CHECK(fixture.interception.installs() == 1);
    }
    SECTION("an interpreter has no guard pages")
    {
        auto const choice =
            engineConfigFrom(with(withEngine("interpreter"), VerbOption::Bounds, "guard-pages"),
                             FeatureChoice::All,
                             TextLimits {},
                             fixture.environment);
        REQUIRE_FALSE(choice.has_value());
        CHECK(choice.error().refusal == isoline::cli::Refusal::CommandLine);
        CHECK(fixture.interception.installs() == 0);
    }
}

TEST_CASE("EngineChoice.anObjectsIdentityBuildsItsEngine")
{
    if (!hostGeneratesCode())
        SKIP("no backend generates code for this host, so no guard-page object is made here");
    auto fixture = isoline::cli::testing::ToolEnvironmentFixture { fakeCpu() };
    auto made = with(withEngine("compiled"), VerbOption::Mode, "deterministic");
    made = with(std::move(made), VerbOption::CpuFeatures, "baseline");
    made = with(std::move(made), VerbOption::Bounds, "guard-pages");
    auto const original = engineConfigFrom(made, FeatureChoice::All, TextLimits {}, fixture.environment);
    REQUIRE(original.has_value());
    auto const identity = api::identityOf(original->inputs);
    auto const bare = VerbArguments { .input = "app.isoline", .options = {}, .trailing = {} };
    SECTION("no option given: the identity's own engine")
    {
        auto const choice =
            engineConfigFrom(identity, FeatureChoice::All, bare, TextLimits {}, fixture.environment);
        REQUIRE(choice.has_value());
        CHECK(api::identityOf(choice->inputs) == identity);
        CHECK(choice->config.identity() == identity);
        CHECK(choice->config.guardPages->layout == identity.guardLayout);
    }
    SECTION("options that agree with it are accepted")
    {
        auto const choice =
            engineConfigFrom(identity, FeatureChoice::All, made, TextLimits {}, fixture.environment);
        REQUIRE(choice.has_value());
        CHECK(choice->config.identity() == identity);
    }
    SECTION("each option that disagrees is a conflict naming it")
    {
        for (auto const& [option, value, name]:
             { std::tuple { VerbOption::Mode, "production", "--mode" },
               std::tuple { VerbOption::Bounds, "explicit", "--bounds" },
               std::tuple { VerbOption::CpuFeatures, "native", "--cpu-features" },
               std::tuple { VerbOption::Engine, "interpreter", "--engine" } })
        {
            INFO(name);
            auto const choice = engineConfigFrom(
                identity, FeatureChoice::All, with(bare, option, value), TextLimits {}, fixture.environment);
            REQUIRE_FALSE(choice.has_value());
            CHECK(choice.error().refusal == isoline::cli::Refusal::CommandLine);
            CHECK(choice.error().message.contains(name));
        }
    }
    SECTION("a --features that disagrees with the identity's proposals is a conflict naming it")
    {
        auto narrow = identity;
        narrow.features = isoline::FeatureSet::none();
        auto const choice = engineConfigFrom(narrow,
                                             FeatureChoice::All,
                                             with(bare, VerbOption::Features, "all"),
                                             TextLimits {},
                                             fixture.environment);
        REQUIRE_FALSE(choice.has_value());
        CHECK(choice.error().refusal == isoline::cli::Refusal::CommandLine);
        CHECK_THAT(choice.error().message, Catch::Matchers::ContainsSubstring("--features"));
    }
    SECTION("a --features that names the identity's own proposals is accepted")
    {
        auto const choice = engineConfigFrom(identity,
                                             FeatureChoice::All,
                                             with(bare, VerbOption::Features, "all"),
                                             TextLimits {},
                                             fixture.environment);
        REQUIRE(choice.has_value());
    }
    SECTION("an identity this host or build cannot honour is an EngineRefused value, never an abort")
    {
        auto foreign = identity;
        foreign.target.abi = identity.target.abi == isoline::compiler::machine::OperatingSystemAbi::Windows
                                 ? isoline::compiler::machine::OperatingSystemAbi::Apple
                                 : isoline::compiler::machine::OperatingSystemAbi::Windows;
        auto const choice =
            engineConfigFrom(foreign, FeatureChoice::All, bare, TextLimits {}, fixture.environment);
        REQUIRE_FALSE(choice.has_value());
        CHECK(choice.error().refusal == isoline::cli::Refusal::EngineRefused);
        CHECK_THAT(choice.error().message, Catch::Matchers::ContainsSubstring("another architecture or ABI"));
    }
    SECTION("an identity of proposals this build does not compile: one not closed over its prerequisites")
    {
        // Every closed set compiles since P5b Task 28 (compiledFeatures() is every feature).
        auto open = identity;
        open.features = isoline::FeatureSet::none().with(isoline::Feature::ReferenceTypes);
        REQUIRE_FALSE(open.features.checkPrerequisites().has_value());
        auto const choice =
            engineConfigFrom(open, FeatureChoice::All, bare, TextLimits {}, fixture.environment);
        REQUIRE_FALSE(choice.has_value());
        CHECK(choice.error().refusal == isoline::cli::Refusal::EngineRefused);
        CHECK_THAT(choice.error().message,
                   Catch::Matchers::ContainsSubstring("needs proposals this build does not compile"));
    }
    SECTION("a guard layout the host's pages cannot honour")
    {
        auto odd = identity;
        odd.guardLayout =
            isoline::runtime::MemoryLayout { .reservationBytes = std::uint64_t { 1 } << 32U,
                                             .guardBytes = (std::uint64_t { 32 } << 20U) + 4096 };
        auto const pages = FixedPageSizeProbe { std::uint64_t { 64 } << 10U };
        auto environment = environmentOf(fixture, fixture.faultHandlers, pages);
        auto const choice = engineConfigFrom(odd, FeatureChoice::All, bare, TextLimits {}, environment);
        REQUIRE_FALSE(choice.has_value());
        CHECK(choice.error().refusal == isoline::cli::Refusal::EngineRefused);
        CHECK_THAT(
            choice.error().message,
            Catch::Matchers::ContainsSubstring("guard-page layout does not fit this host's page size"));
    }
    SECTION("an identity that is no compiled engine's")
    {
        auto interpreted = identity;
        interpreted.engine = api::ExecutionEngine::Interpreter;
        auto const choice =
            engineConfigFrom(interpreted, FeatureChoice::All, bare, TextLimits {}, fixture.environment);
        REQUIRE_FALSE(choice.has_value());
        CHECK(choice.error().refusal == isoline::cli::Refusal::EngineRefused);
        CHECK_THAT(choice.error().message, Catch::Matchers::ContainsSubstring("is not the compiled one"));
    }
}

TEST_CASE("EngineChoice.aRefusedHandlerSaysWhy")
{
    // A fault handler that cannot be had: the refusal carries the handler's own reason.
    auto fixture = isoline::cli::testing::ToolEnvironmentFixture {};
    auto error = isoline::execution::FaultHandlerError::AlreadyInstalled;
    auto words = std::string_view { "another handler is installed already" };
    SECTION("another handler is installed")
    {
    }
    SECTION("the system refuses the interception")
    {
        error = isoline::execution::FaultHandlerError::InstallRefused;
        words = "the system refused the interception";
    }
    SECTION("no backend generates code for this host")
    {
        error = isoline::execution::FaultHandlerError::NoHostTarget;
        words = "no backend generates code for this host";
    }
    auto provider = RefusingProvider { error };
    auto environment = environmentOf(fixture, provider, fixture.pageSizeProbe);
    auto const guard = with(withEngine("compiled"), VerbOption::Bounds, "guard-pages");
    auto const choice = engineConfigFrom(guard, FeatureChoice::All, TextLimits {}, environment);
    REQUIRE_FALSE(choice.has_value());
    CHECK(choice.error().refusal == isoline::cli::Refusal::EngineRefused);
    CHECK_THAT(choice.error().message, Catch::Matchers::ContainsSubstring(std::string { words }));
}

TEST_CASE("EngineChoice.nativeAcceptsAnObjectItsOwnHostMade")
{
    // An identity names only the CPU features a lowering reads (isoline#108): readByLowering() of the probe's
    // set, AVX-VNNI included since its VEX dot rows (P5b D23). `--cpu-features native` on the host that made
    // the object compares by those same features, so it is accepted there, not refused as a conflict with the
    // probe's full set.
    auto fixture = isoline::cli::testing::ToolEnvironmentFixture { fakeCpu().with(
        isoline::compiler::machine::CpuFeature::AvxVnni) };
    auto const native = with(withEngine("compiled"), VerbOption::CpuFeatures, "native");
    auto const made = engineConfigFrom(native, FeatureChoice::All, TextLimits {}, fixture.environment);
    REQUIRE(made.has_value());
    auto const identity = api::identityOf(made->inputs);
    REQUIRE(identity.target.features
            == isoline::compiler::machine::readByLowering(
                fakeCpu().with(isoline::compiler::machine::CpuFeature::AvxVnni)));
    auto const again =
        engineConfigFrom(identity,
                         FeatureChoice::All,
                         with(VerbArguments { .input = "app.isoline", .options = {}, .trailing = {} },
                              VerbOption::CpuFeatures,
                              "native"),
                         TextLimits {},
                         fixture.environment);
    REQUIRE(again.has_value());
    CHECK(again->config.identity() == identity);
}
