// SPDX-License-Identifier: Apache-2.0
// The mechanical 100 % check's static half (P14a D11, Task 19): the WIT's functions, the generator's bound
// functions and the substitutes agree. Which obligations a run reached is scripts/wasi-coverage.py's half.
//
// The obligations are two tables: WASI 0.3.2's functions, and those of the WASI 0.2.9 interfaces D13's
// exception serves (BoundFunctions spells them `…@0.2.9#…`, and wasi:io, which has one version, bare).

#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/interfaces/catch_interfaces_registry_hub.hpp>
#include <catch2/interfaces/catch_interfaces_testcase.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "Substitutes.hpp"
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/compat/Wasi029.hpp>
#include <isoline/wasi/generated/BoundFunctions.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wit/Functions.hpp>
#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/WitLimits.hpp>
#include <isoline/wit/testing/WitSources.hpp>

using isoline::component::api::typed::BindingDirection;
using isoline::wasi::conformance::ServiceRequirementRows;
using isoline::wasi::conformance::Substitutes;
namespace wit = isoline::wit;

namespace
{

/// An obligation: a bound path and its direction.
using Obligation = std::pair<std::string, BindingDirection>;

/// The vendored WASI and the union world, resolved with @p gates.
[[nodiscard]] wit::Resolve resolveHost(wit::GateConfig const& gates = {})
{
    auto resolved =
        wit::resolve(wit::testing::vendoredWasi(ISOLINE_SOURCE_DIR, wit::testing::HostWorld::Included),
                     gates,
                     wit::WitLimits {});
    if (!resolved)
        FAIL(wit::describe(resolved.error()));
    return std::move(*resolved);
}

/// @p direction as the bindings spell it.
[[nodiscard]] BindingDirection bindingOf(wit::Direction direction)
{
    return direction == wit::Direction::Import ? BindingDirection::Import : BindingDirection::Export;
}

/// The (path, direction) of every function the union world reaches, with @p gates; functionsOf spells no
/// version.
[[nodiscard]] std::set<Obligation> witObligations(wit::GateConfig const& gates = {})
{
    auto const graph = resolveHost(gates);
    auto const world = graph.findWorld("isoline:host/wasi");
    REQUIRE(world.has_value());
    auto obligations = std::set<Obligation> {};
    for (auto const& function: wit::functionsOf(graph, *world))
        obligations.emplace(function.path, bindingOf(function.direction));
    return obligations;
}

/// @p path without its `@version`.
[[nodiscard]] std::string unversioned(std::string_view path)
{
    auto const at = path.find('@');
    if (at == std::string_view::npos)
        return std::string { path };
    auto const hash = path.find('#', at);
    return std::string { path.substr(0, at) } + std::string { path.substr(hash) };
}

/// Whether the bound @p path is one of the WASI 0.2.9 layer's.
[[nodiscard]] bool isLayerPath(std::string_view path)
{
    return path.contains("@0.2.9#") || path.starts_with("wasi:io/");
}

/// The interface of @p path, unversioned: what precedes `#`.
[[nodiscard]] std::string interfaceOf(std::string_view path)
{
    return unversioned(path).substr(0, unversioned(path).find('#'));
}

/// Whether @p row is a bound function.
[[nodiscard]] bool isBound(isoline::wasi::conformance::SubstituteRow const& row)
{
    return std::ranges::any_of(isoline::wasi::generated::boundFunctions(), [&row](auto const& bound) {
        return bound.path == row.function && bound.direction == row.direction;
    });
}

/// The bytes of the checked-in dummy world @p name (tests/wasi/worlds/make-dummy-worlds.sh).
[[nodiscard]] std::vector<std::byte> dummyWorld(std::string_view name)
{
    auto const path = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "wasi" / "worlds"
                      / (std::string { name } + ".dummy.wasm");
    auto file = std::ifstream { path, std::ios::binary };
    REQUIRE(file.good());
    auto bytes = std::vector<std::byte> {};
    for (auto const character: std::vector<char> { std::istreambuf_iterator<char> { file }, {} })
        bytes.push_back(static_cast<std::byte>(character));
    return bytes;
}

} // namespace

TEST_CASE("Coverage.linkerSatisfiesEveryImport")
{
    // Each dummy world imports every interface of what Isoline implements: P14a's WASI 0.3.2 packages, and
    // the 0.2.9 layer. The host's linker satisfies every import of each, by a definition or by types alone.
    namespace api = isoline::component::api;
    auto fixture = isoline::wasi::testing::WasiFixture {};
    auto host = isoline::wasi::WasiHost { fixture.services(), isoline::wasi::WasiLimits {} };
    auto linker = api::Linker { api::ComponentConfig {} };
    REQUIRE(host.define(linker).has_value());
    auto harness = api::testing::ApiHarness {};
    auto const config = api::ComponentConfig {
        .features =
            isoline::component::runtime::testing::asyncOptions(isoline::api::ExecutionEngine::Reference)
                .features.with(isoline::component::ComponentFeature::MoreAsyncBuiltins)
    };
    for (auto const world: { "p14a", "wasi029" })
    {
        auto const component = harness.load(dummyWorld(world), config);
        auto const resolutions = linker.resolve(component);
        CHECK_FALSE(resolutions.empty());
        for (auto const& resolution: resolutions)
        {
            INFO(world << ": " << resolution.name);
            CHECK((std::holds_alternative<api::Satisfied>(resolution.outcome)
                   || std::holds_alternative<api::SatisfiedByTypes>(resolution.outcome)));
        }
    }
}

TEST_CASE("Coverage.witEqualsBound")
{
    auto bound = std::set<Obligation> {};
    auto layer = std::set<Obligation> {};
    auto current = std::set<Obligation> {};
    for (auto const& function: isoline::wasi::generated::boundFunctions())
    {
        bound.emplace(unversioned(function.path), function.direction);
        (isLayerPath(function.path) ? layer : current)
            .emplace(std::string { function.path }, function.direction);
    }
    auto const fromWit = witObligations();
    for (auto const& [path, direction]: fromWit)
        if (!bound.contains({ path, direction }))
            FAIL_CHECK("in the WIT, not bound: " << path);
    for (auto const& [path, direction]: bound)
        if (!fromWit.contains({ path, direction }))
            FAIL_CHECK("bound, not in the WIT: " << path);
    // The split (D11, D13): 128 obligations of WASI 0.3.2 (127 functions, wasi:http/handler#handle both
    // ways), and 33 of the 0.2.9 layer, which share 7 unversioned paths with 0.3.2 (hence the WIT's 154).
    CHECK(fromWit.size() == 154);
    CHECK(current.size() == 128);
    CHECK(layer.size() == 33);
    auto inScope = std::size_t { 0 };
    for (auto const& [path, direction]: current)
        for (auto const package: { "wasi:cli/", "wasi:clocks/", "wasi:filesystem/", "wasi:random/" })
            if (path.starts_with(package))
                ++inScope;
    CHECK(inScope == 49);
    // Every layer function is one of D13's 14 interfaces'; terminal-input and terminal-output have resources
    // and no function, so 12 of them hold the 33.
    auto rowInterfaces = std::set<std::string> {};
    for (auto const& row: isoline::wasi::compat::wasi029Rows())
        rowInterfaces.insert(unversioned(std::string { row.interface } + "#"));
    CHECK(rowInterfaces.size() == 14);
    auto layerInterfaces = std::set<std::string> {};
    for (auto const& [path, direction]: layer)
    {
        INFO(path);
        CHECK(rowInterfaces.contains(interfaceOf(path) + "#"));
        layerInterfaces.insert(interfaceOf(path));
    }
    CHECK(layerInterfaces.size() == 12);
}

TEST_CASE("Coverage.excludedAreUnstable")
{
    // What the WIT has beyond the default gates is the 3 `@unstable` functions of clocks-timezone, and none
    // is bound.
    auto const stable = witObligations();
    auto const all = witObligations(wit::GateConfig { .enabledFeatures = { "clocks-timezone" } });
    auto excluded = std::set<Obligation> {};
    std::ranges::set_difference(all, stable, std::inserter(excluded, excluded.end()));
    CHECK(excluded.size() == 3);
    for (auto const& [path, direction]: excluded)
    {
        INFO(path);
        CHECK(path.starts_with("wasi:clocks/timezone#"));
        CHECK_FALSE(std::ranges::any_of(isoline::wasi::generated::boundFunctions(),
                                        [&path](auto const& bound) { return bound.path == path; }));
    }
}

TEST_CASE("Coverage.substitutesNameRealTests")
{
    auto names = std::set<std::string> {};
    for (auto const& test: Catch::getRegistryHub().getTestCaseRegistry().getAllTests())
        names.insert(test.getTestCaseInfo().name);
    auto seen = std::set<Obligation> {};
    for (auto const& row: Substitutes)
    {
        INFO(row.function << " -> " << row.testName);
        CHECK(names.contains(std::string { row.testName }));
        CHECK(isBound(row));
        CHECK_FALSE(row.reason.empty());
        CHECK(seen.emplace(std::string { row.function }, row.direction).second);
    }
}

TEST_CASE("Coverage.nativeWhereRequired")
{
    for (auto const& row: Substitutes)
        for (auto const& requirement: ServiceRequirementRows)
            if (row.function.starts_with(requirement.interfacePrefix))
            {
                INFO(row.function << " -> " << row.testName);
                CHECK(row.services == requirement.required);
            }
}
