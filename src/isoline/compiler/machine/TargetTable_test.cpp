// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <optional>
#include <ranges>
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

using isoline::compiler::CompileErrorCode;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::createTarget;
using isoline::compiler::machine::EngineOffer;
using isoline::compiler::machine::offeredTargetRowOf;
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
    for (auto const index: std::views::iota(std::size_t { 1 }, rows.size()))
        CHECK(rows[index - 1].architecture < rows[index].architecture);
    for (auto const& row: rows)
    {
        CHECK(targetRowOf(row.architecture) == &row);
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
    // Arm64's backend compiles, and its suites run its code, but the engine withholds it until P6 Task 13.
    REQUIRE(targetRowOf(Architecture::Arm64) != nullptr);
    CHECK(targetRowOf(Architecture::Arm64)->engine == EngineOffer::Withheld);
    CHECK(offeredTargetRowOf(Architecture::Arm64) == nullptr);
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
