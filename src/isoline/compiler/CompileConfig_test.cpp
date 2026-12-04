// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <thread>
#include <tuple>
#include <type_traits>

#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::compiler::BoundsMode;
using isoline::compiler::CancellationState;
using isoline::compiler::CompileCancellation;
using isoline::compiler::CompileConfig;
using isoline::compiler::CompileLimits;
using isoline::compiler::ObserverPolls;
using isoline::compiler::SpectreGuard;
using isoline::compiler::machine::TargetDescription;
using isoline::runtime::ExecutionMode;

// The target and the mode are required: a configuration names both, or does not compile.
static_assert(!std::is_default_constructible_v<CompileConfig>);
static_assert(!std::is_constructible_v<CompileConfig, TargetDescription>);
static_assert(std::is_constructible_v<CompileConfig, TargetDescription, ExecutionMode>);

TEST_CASE("CompileConfig.defaults")
{
    // The plan's published caps (Decisions, "Compile caps"), and the Spectre guard on.
    auto const limits = CompileLimits {};
    CHECK(limits.maxFunctionBodyUnits == 7'654'321);
    CHECK(limits.maxFunctionInstructions == 4'000'000);
    CHECK(limits.maxBlockParameters == 100'000);
    CHECK(limits.maxTotalBlockParameters == 4'000'000);
    CHECK(limits.maxPoolEntries == 4'294'967'295);
    CHECK(limits.maxBranchArguments == 16'000'000);
    CHECK(limits.maxLiveInEntries == uint64_t { 1 } << 24U);
    CHECK(limits.artifactBytesFloor == uint64_t { 64 } * 1024);
    CHECK(limits.artifactBytesCeiling == uint64_t { 64 } << 20U);
    CHECK(limits.artifactBytesPerMemoryAccess == 20);
    auto const config = CompileConfig { TargetDescription {}, ExecutionMode::Production };
    CHECK(config.spectre == SpectreGuard::Enabled);
    CHECK(config.limits == limits);
    static_assert(SpectreGuard {} == SpectreGuard::Disabled, "the zero value is the negative case");
}

TEST_CASE("CompileConfig.equalityCoversEveryField")
{
    auto const base = CompileConfig { TargetDescription {}, ExecutionMode::Production };
    CHECK(base == CompileConfig { TargetDescription {}, ExecutionMode::Production });
    auto spectre = base;
    spectre.spectre = SpectreGuard::Disabled;
    CHECK(spectre != base);
    auto mode = base;
    mode.mode = ExecutionMode::Deterministic;
    CHECK(mode != base);
    auto target = base;
    target.target.abi = isoline::compiler::machine::OperatingSystemAbi::Windows;
    CHECK(target != base);
    auto limits = base;
    limits.limits.artifactBytesFloor = 1;
    CHECK(limits != base);
    auto ceiling = base;
    ceiling.limits.artifactBytesCeiling = 1;
    CHECK(ceiling != base);
    auto perAccess = base;
    perAccess.limits.artifactBytesPerMemoryAccess = 1;
    CHECK(perAccess != base);
    auto liveSet = base;
    liveSet.limits.maxLiveInEntries = 1;
    CHECK(liveSet != base);
}

TEST_CASE("CompileConfig.featuresChangeTheIdentity")
{
    // The features are part of a compile's identity (P5b Decision D6): every compiled one by default, and a
    // configuration that differs in one, TailCall here, is another compile.
    auto const base = CompileConfig { TargetDescription {}, ExecutionMode::Production };
    CHECK(base.features == isoline::compiler::compiledFeatures());
    auto flipped = base;
    flipped.features = base.features.has(isoline::Feature::TailCall)
                           ? base.features.without(isoline::Feature::TailCall)
                           : base.features.with(isoline::Feature::TailCall);
    CHECK(flipped != base);
    auto narrowed = base;
    narrowed.features = base.features.without(isoline::Feature::Memory64);
    CHECK(narrowed != base);
    auto const given =
        CompileConfig { TargetDescription {},   ExecutionMode::Production, SpectreGuard::Enabled,
                        CompileLimits {},       BoundsMode::Explicit,      {},
                        ObserverPolls::Omitted, narrowed.features };
    CHECK(given == narrowed);
}

TEST_CASE("Contract.CompileConfig.explicitModeHasNoLayout", "[.contract]")
{
    // Explicit code relies on no layout: one given anyway would split the artifact key of identical code.
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = CompileConfig { TargetDescription {},
                                  ExecutionMode::Production,
                                  SpectreGuard::Enabled,
                                  CompileLimits {},
                                  BoundsMode::Explicit,
                                  isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                                   .guardBytes = uint64_t { 1 } << 16 } };
    FAIL("SURVIVED");
}

TEST_CASE("CompileCancellation.startsRunningAndStaysCancelled")
{
    auto cancellation = CompileCancellation {};
    CHECK(cancellation.state() == CancellationState::Running);
    cancellation.cancel();
    CHECK(cancellation.state() == CancellationState::Cancelled);
    cancellation.cancel();
    CHECK(cancellation.state() == CancellationState::Cancelled);
}

TEST_CASE("CompileCancellation.fromAnotherThread", "[threading]")
{
    auto cancellation = CompileCancellation {};
    auto canceller = std::thread { [&cancellation] { cancellation.cancel(); } };
    canceller.join();
    CHECK(cancellation.state() == CancellationState::Cancelled);
}
