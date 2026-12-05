// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>

#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>

namespace api = isoline::api;
namespace execution = isoline::execution;

namespace
{

/// A provider that counts how often it is asked, and answers with a handler or a refusal.
class CountingProvider final: public api::IFaultHandlerProvider
{
  public:
    /// @param answer What every request is answered with.
    explicit CountingProvider(api::FaultHandlerResult answer): _answer(std::move(answer)) {}

    [[nodiscard]] api::FaultHandlerResult handler() override
    {
        ++_asked;
        return _answer;
    }

    /// @return How often the handler was asked for.
    [[nodiscard]] int asked() const noexcept { return _asked; }

  private:
    api::FaultHandlerResult _answer; ///< The answer.
    int _asked = 0;                  ///< The requests so far.
};

/// What chooseEngine() reads, over the host's probes and a provider that refuses.
struct Host
{
    execution::HostCpuFeatureProbe cpu {};
    execution::HostPageSizeProbe pages {};
    CountingProvider provider { std::unexpected { execution::FaultHandlerError::InstallRefused } };

    /// @return The environment over the members.
    [[nodiscard]] api::EngineChoiceEnvironment environment()
    {
        return api::EngineChoiceEnvironment { .cpuProbe = cpu,
                                              .pageSizeProbe = pages,
                                              .faultHandlers = provider };
    }
};

} // namespace

TEST_CASE("ChooseEngine.guardPagesNeedTheCompiledEngine")
{
    auto host = Host {};
    for (auto const engine: { api::ExecutionEngine::Reference, api::ExecutionEngine::Interpreter })
    {
        auto const choice = api::chooseEngine(
            api::EngineChoiceRequest { .engine = engine, .bounds = api::BoundsChoice::GuardPages },
            host.environment());
        REQUIRE_FALSE(choice.has_value());
        CHECK(choice.error().reason == api::EngineChoiceError::GuardPagesNeedCompiledEngine);
    }
    CHECK(host.provider.asked() == 0);
}

TEST_CASE("ChooseEngine.aRefusedHandlerIsAValueAndExplicitBoundsNeverAskForOne")
{
    auto host = Host {};
    auto const explicitBounds = api::chooseEngine(api::EngineChoiceRequest {}, host.environment());
    REQUIRE(explicitBounds.has_value());
    CHECK_FALSE(explicitBounds->config.guardPages.has_value());
    CHECK(host.provider.asked() == 0);
    auto const guard = api::chooseEngine(api::EngineChoiceRequest { .bounds = api::BoundsChoice::GuardPages },
                                         host.environment());
    REQUIRE_FALSE(guard.has_value());
    CHECK(guard.error().reason == api::EngineChoiceError::FaultHandlerUnavailable);
    CHECK(guard.error().handlerError == execution::FaultHandlerError::InstallRefused);
    CHECK(host.provider.asked() == 1);
}

TEST_CASE("ChooseEngine.theCompiledEngineTakesTheCompiledPartAndTheChosenCpuFeatures")
{
    auto host = Host {};
    auto const native = api::chooseEngine(
        api::EngineChoiceRequest { .features = isoline::FeatureSet::wasm3() }, host.environment());
    REQUIRE(native.has_value());
    CHECK(isoline::compiler::compiledFeatures().includes(native->config.features));
    CHECK(native->config.cpuFeatures == host.cpu.features());
    CHECK(api::identityOf(native->inputs) == native->config.identity());
    auto const baseline = api::chooseEngine(
        api::EngineChoiceRequest { .cpuFeatures = api::CpuFeatureChoice::Baseline }, host.environment());
    REQUIRE(baseline.has_value());
    CHECK(baseline->config.cpuFeatures == isoline::compiler::machine::CpuFeatures {});
    auto const interpreted = api::chooseEngine(
        api::EngineChoiceRequest { .engine = api::ExecutionEngine::Interpreter }, host.environment());
    REQUIRE(interpreted.has_value());
    CHECK_FALSE(interpreted->config.cpuFeatures.has_value());
}

TEST_CASE("ChooseEngine.identityRoundTrips")
{
    auto host = Host {};
    auto const original =
        api::chooseEngine(api::EngineChoiceRequest { .mode = api::ExecutionMode::Deterministic,
                                                     .cpuFeatures = api::CpuFeatureChoice::Baseline },
                          host.environment());
    REQUIRE(original.has_value());
    auto const identity = api::identityOf(original->inputs);
    auto const rebuilt = api::chooseEngine(identity, api::LoadLimits {}, host.environment());
    REQUIRE(rebuilt.has_value());
    CHECK(rebuilt->config.identity() == identity);
    CHECK(api::identityOf(rebuilt->inputs) == identity);
    CHECK(rebuilt->config.nativeStackBytes == original->config.nativeStackBytes);
    SECTION("an Engine admits the configuration of the request and that of its identity")
    {
        // The constructor asserts what the engine row requires, the deterministic native stack among it: a
        // choice that did not cover it would abort here.
        auto const fromRequest = api::Engine { original->config };
        auto const fromIdentity = api::Engine { rebuilt->config };
        CHECK(fromRequest.config().identity() == identity);
        CHECK(fromIdentity.config().identity() == identity);
    }
    SECTION("an identity that is not the compiled engine's")
    {
        auto interpreted = identity;
        interpreted.engine = api::ExecutionEngine::Interpreter;
        auto const refused = api::chooseEngine(interpreted, api::LoadLimits {}, host.environment());
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().reason == api::EngineChoiceError::IdentityNotCompiled);
    }
    SECTION("an identity with guard pages asks for the handler with the layout it recorded")
    {
        auto guarded = identity;
        guarded.guardLayout = isoline::runtime::layoutOf(
            api::hostLayoutRow(), api::StoreLimits {}.maxMemoryBytes, host.pages.pageSize());
        auto const refused = api::chooseEngine(guarded, api::LoadLimits {}, host.environment());
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().reason == api::EngineChoiceError::FaultHandlerUnavailable);
        CHECK(host.provider.asked() == 1);
    }
}

TEST_CASE("ChooseEngine.theHostRowIsTheOneTheBuildSelected")
{
    // CMake names the definition it linked (ISOLINE_HOST_LAYOUT_ROW_FILE), so the expectation is read from
    // the selection itself rather than re-derived from the operating system.
    auto const linked = std::string_view { ISOLINE_HOST_LAYOUT_ROW_FILE };
    CHECK(api::hostLayoutRow()
          == (linked == "api/HostLayoutRowFreeBsd.cpp" ? isoline::runtime::LayoutRow::Capped
                                                       : isoline::runtime::LayoutRow::WasmtimeParity));
    CHECK((linked == "api/HostLayoutRowFreeBsd.cpp" || linked == "api/HostLayoutRowDefault.cpp"));
}

TEST_CASE("ChooseEngine.anIdentityThisHostCannotHonourIsARefusalValue")
{
    // The identity is an object's content: whatever it says that Engine's constructor would assert is a
    // refusal here, and no handler is asked for before one.
    auto host = Host {};
    auto const original = api::chooseEngine(
        api::EngineChoiceRequest { .cpuFeatures = api::CpuFeatureChoice::Baseline }, host.environment());
    REQUIRE(original.has_value());
    auto const identity = api::identityOf(original->inputs);
    auto const refuse = [&](api::EngineIdentity const& made) {
        auto const refused = api::chooseEngine(made, api::LoadLimits {}, host.environment());
        REQUIRE_FALSE(refused.has_value());
        CHECK_FALSE(refused.error().handlerError.has_value());
        return refused.error().reason;
    };
    SECTION("another architecture")
    {
        auto foreign = identity;
        foreign.target.architecture =
            identity.target.architecture == isoline::compiler::machine::Architecture::X64
                ? isoline::compiler::machine::Architecture::Arm64
                : isoline::compiler::machine::Architecture::X64;
        CHECK(refuse(foreign) == api::EngineChoiceError::IdentityNotThisHost);
    }
    SECTION("another ABI")
    {
        auto foreign = identity;
        foreign.target.abi = identity.target.abi == isoline::compiler::machine::OperatingSystemAbi::Windows
                                 ? isoline::compiler::machine::OperatingSystemAbi::Apple
                                 : isoline::compiler::machine::OperatingSystemAbi::Windows;
        CHECK(refuse(foreign) == api::EngineChoiceError::IdentityNotThisHost);
    }
    SECTION("proposals this build does not compile")
    {
        auto wider = identity;
        wider.features = isoline::FeatureSet::all().withPrerequisites();
        REQUIRE_FALSE(isoline::compiler::compiledFeatures().includes(wider.features));
        CHECK(refuse(wider) == api::EngineChoiceError::IdentityFeaturesNotCompiled);
    }
    SECTION("proposals not closed over their prerequisites")
    {
        auto open = identity;
        open.features = isoline::FeatureSet::none().with(isoline::Feature::ReferenceTypes);
        REQUIRE_FALSE(open.features.checkPrerequisites().has_value());
        CHECK(refuse(open) == api::EngineChoiceError::IdentityFeaturesNotCompiled);
    }
    SECTION("a guard layout the page size cannot honour")
    {
        auto const page = host.pages.pageSize();
        auto const valid =
            isoline::runtime::MemoryLayout { .reservationBytes = page * 16, .guardBytes = page * 2 };
        auto layout = valid;
        SECTION("no guard")
        {
            layout.guardBytes = 0;
        }
        SECTION("a guard that is no page multiple")
        {
            layout.guardBytes = page + 1;
        }
        SECTION("a reservation that is no page multiple")
        {
            layout.reservationBytes = (page * 16) + 1;
        }
        SECTION("a guard past the maximum")
        {
            layout.guardBytes = ((isoline::runtime::MaximumGuardBytes / page) + 1) * page;
        }
        SECTION("a page-aligned reservation whose end passes 2^64")
        {
            layout.reservationBytes = std::numeric_limits<uint64_t>::max() - (page - 1);
            REQUIRE(layout.reservationBytes % page == 0);
            REQUIRE_FALSE(isoline::runtime::isWellFormed(layout));
        }
        auto guarded = identity;
        guarded.guardLayout = layout;
        CHECK(refuse(guarded) == api::EngineChoiceError::IdentityLayoutNotThisHost);
        CHECK(host.provider.asked() == 0);
    }
}

TEST_CASE("ChooseEngine.theChoiceOwnsEveryIdentityRelevantField")
{
    auto host = Host {};
    SECTION("the interpreter's dispatch reaches the config and the identity inputs")
    {
        for (auto const dispatch: isoline::interpreter::availableDispatches())
        {
            auto const choice =
                api::chooseEngine(api::EngineChoiceRequest { .engine = api::ExecutionEngine::Interpreter,
                                                             .dispatch = dispatch },
                                  host.environment());
            REQUIRE(choice.has_value());
            CHECK(choice->config.dispatch == dispatch);
            CHECK(choice->inputs.dispatch == dispatch);
            CHECK(api::identityOf(choice->inputs) == choice->config.identity());
            CHECK(api::identityOf(choice->inputs).dispatch == dispatch);
        }
    }
    SECTION("the profiler fields reach the config and stay out of the identity")
    {
        auto const sink = std::shared_ptr<execution::IProfilerSink> {};
        auto const plain = api::chooseEngine(api::EngineChoiceRequest {}, host.environment());
        auto const profiled =
            api::chooseEngine(api::EngineChoiceRequest { .profilerOutput = execution::ProfilerOutput::PerfMap,
                                                         .profilerSink = sink },
                              host.environment());
        REQUIRE(plain.has_value());
        REQUIRE(profiled.has_value());
        CHECK(profiled->config.profilerOutput == execution::ProfilerOutput::PerfMap);
        CHECK(api::identityOf(profiled->inputs) == api::identityOf(plain->inputs));
    }
}
