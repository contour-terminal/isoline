// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>

using isoline::compiler::CompileErrorCode;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::createTarget;
using isoline::compiler::machine::EngineOffer;
using isoline::compiler::machine::GuardPageOffer;
using isoline::compiler::machine::offeredTargetRowOf;
using isoline::compiler::machine::offersGuardPages;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::TargetDescription;
using isoline::compiler::machine::targetRowOf;
using isoline::compiler::machine::targetRows;

namespace
{

/// How the build's CMake list (isolineCompiledArchitectures) spells @p architecture.
[[nodiscard]] std::string_view cmakeNameOf(Architecture architecture) noexcept
{
    return architecture == Architecture::X64 ? "X64" : "Arm64";
}

} // namespace

TEST_CASE("TargetTable.oneRowPerArchitecture")
{
    // The rows are in Architecture order, one per backend, each constructing its own architecture's target
    // with its published frame rule; an architecture without a row has no backend.
    auto const rows = targetRows();
    REQUIRE_FALSE(rows.empty());
    CHECK(rows.front().architecture == Architecture::X64);
    CHECK(rows.front().frameRule == isoline::compiler::x86_64::X64FrameRule);
    // x86-64's pinned registers as the fault handler reads them: r15, r14, rbp.
    CHECK(rows.front().registerRoles
          == isoline::compiler::machine::RegisterRoles {
              .executionState = 15, .instanceContext = 14, .framePointer = 5 });
    // arm64's: x28, x27, x29.
    REQUIRE(targetRowOf(Architecture::Arm64) != nullptr);
    CHECK(targetRowOf(Architecture::Arm64)->registerRoles
          == isoline::compiler::machine::RegisterRoles {
              .executionState = 28, .instanceContext = 27, .framePointer = 29 });
    for (auto const index: std::views::iota(std::size_t { 1 }, rows.size()))
        CHECK(rows[index - 1].architecture < rows[index].architecture);
    for (auto const& row: rows)
    {
        CHECK(targetRowOf(row.architecture) == &row);
        CHECK(&isoline::compiler::machine::targetRowFor(row.architecture) == &row);
        auto const target = createTarget(
            TargetDescription { .architecture = row.architecture, .abi = OperatingSystemAbi::SystemV });
        REQUIRE(target.has_value());
        CHECK((*target)->description().architecture == row.architecture);
        CHECK((*target)->frameRule() == row.frameRule);
        // The engine runs, and its executor's frame rule names, only an offered backend.
        auto const offered = row.engine == EngineOffer::Offered;
        CHECK((offeredTargetRowOf(row.architecture) == &row) == offered);
        CHECK(isoline::execution::frameRuleOf(row.architecture)
              == (offered ? std::optional { row.frameRule } : std::nullopt));
    }
    // Both backends are offered: the engine runs arm64's code as it runs x86-64's.
    REQUIRE(targetRowOf(Architecture::Arm64) != nullptr);
    CHECK(targetRowOf(Architecture::Arm64)->engine == EngineOffer::Offered);
    CHECK(offeredTargetRowOf(Architecture::Arm64) == targetRowOf(Architecture::Arm64));
    CHECK(targetRowOf(std::nullopt) == nullptr);
    CHECK(offeredTargetRowOf(std::nullopt) == nullptr);
    // A description its row's backend cannot serve is refused by the backend.
    auto const refused =
        createTarget(TargetDescription { .architecture = Architecture::Arm64,
                                         .features = isoline::compiler::machine::CpuFeatures {}.with(
                                             isoline::compiler::machine::CpuFeature::Sse41) });
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::UnsupportedTarget);
    // The host has a backend exactly when its architecture's row is offered.
    CHECK(isoline::execution::hostFrameRule().has_value()
          == (offeredTargetRowOf(isoline::HostArchitecture) != nullptr));
}

TEST_CASE("TargetTable.withheldAndMissingRowsOfferNothing")
{
    // A table of a test's own: x86-64's row offered, arm64's withheld, as P6's was until Task 13. A withheld
    // backend still has its row but runs no engine, and its executor names no frame rule; an architecture a
    // table leaves out has neither.
    auto const& x64 = targetRows()[0];
    REQUIRE(x64.architecture == Architecture::X64);
    auto const withheld = std::to_array<isoline::compiler::machine::TargetRow>({
        x64,
        { .architecture = Architecture::Arm64,
          .engine = EngineOffer::Withheld,
          .frameRule = x64.frameRule,
          .create = x64.create },
    });
    CHECK(targetRowOf(withheld, Architecture::Arm64) == &withheld[1]);
    CHECK(offeredTargetRowOf(withheld, Architecture::Arm64) == nullptr);
    CHECK(offeredTargetRowOf(withheld, Architecture::X64) == withheld.data());
    CHECK_FALSE(isoline::execution::frameRuleOf(withheld, Architecture::Arm64).has_value());
    CHECK(isoline::execution::frameRuleOf(withheld, Architecture::X64) == std::optional { x64.frameRule });
    auto const x64Only = std::span { withheld }.first(1);
    CHECK(targetRowOf(x64Only, Architecture::Arm64) == nullptr);
    CHECK(offeredTargetRowOf(x64Only, Architecture::Arm64) == nullptr);
    CHECK_FALSE(isoline::execution::frameRuleOf(x64Only, Architecture::Arm64).has_value());
    CHECK(targetRowOf(x64Only, std::nullopt) == nullptr);
}

TEST_CASE("TargetTable.guardPageCodeIsTheRowsOffer")
{
    // The row answers, whatever its engine offer: a table of a test's own withholds guard-page code from
    // x86-64 and offers it on arm64; an architecture the table leaves out, or none, offers none.
    auto const& x64 = targetRows()[0];
    REQUIRE(x64.architecture == Architecture::X64);
    auto const swapped = std::to_array<isoline::compiler::machine::TargetRow>({
        { .architecture = Architecture::X64,
          .engine = EngineOffer::Offered,
          .guardPages = GuardPageOffer::Withheld,
          .frameRule = x64.frameRule,
          .create = x64.create },
        { .architecture = Architecture::Arm64,
          .engine = EngineOffer::Withheld,
          .guardPages = GuardPageOffer::Offered,
          .frameRule = x64.frameRule,
          .create = x64.create },
    });
    CHECK_FALSE(offersGuardPages(swapped, Architecture::X64));
    CHECK(offersGuardPages(swapped, Architecture::Arm64));
    CHECK_FALSE(offersGuardPages(std::span { swapped }.first(1), Architecture::Arm64));
    CHECK_FALSE(offersGuardPages(swapped, std::nullopt));
    for (auto const& row: targetRows())
        CHECK(offersGuardPages(row.architecture) == (row.guardPages == GuardPageOffer::Offered));
    CHECK_FALSE(offersGuardPages(std::nullopt));
}

TEST_CASE("TargetTable.compiledCodeRunsWhereABackendIsOfferedAndTheFloatRowPins")
{
    // hostRunsCompiledCode()'s decision, of every host: a backend offered for its architecture, and a float
    // row that pins the control register; either missing, and the compiled engine runs nothing there.
    using isoline::runtime::FloatEnvironmentPinning;
    auto const rule = std::optional { targetRows()[0].frameRule };
    CHECK(isoline::execution::runsCompiledCode(rule, FloatEnvironmentPinning::Pinned));
    CHECK_FALSE(isoline::execution::runsCompiledCode(rule, FloatEnvironmentPinning::Portable));
    CHECK_FALSE(isoline::execution::runsCompiledCode(std::nullopt, FloatEnvironmentPinning::Pinned));
    CHECK_FALSE(isoline::execution::runsCompiledCode(std::nullopt, FloatEnvironmentPinning::Portable));
    CHECK(isoline::execution::hostRunsCompiledCode()
          == isoline::execution::runsCompiledCode(isoline::execution::hostFrameRule(),
                                                  isoline::HostFloatEnvironmentPinning));
}

TEST_CASE("TargetTable.rowsAreTheBuildsBackends")
{
    // CMake registers the compiled engine's tests (spec.compiled.*) for the architectures it lists
    // (isolineCompiledArchitectures): the table's, in its order.
    auto names = std::vector<std::string_view> {};
    for (auto const& row: targetRows())
        if (row.engine == EngineOffer::Offered)
            names.push_back(cmakeNameOf(row.architecture));
    auto listed = std::vector<std::string_view> {};
    for (auto const name: std::string_view { ISOLINE_TEST_COMPILED_ARCHITECTURES } | std::views::split(','))
        listed.emplace_back(name.begin(), name.end());
    CHECK(names == listed);
}
