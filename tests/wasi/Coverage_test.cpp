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
#include <array>
#include <cstddef>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "DummyWorlds.hpp"
#include "Substitutes.hpp"
#include <isoline/component/api/Linker.hpp>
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
using isoline::wasi::conformance::TestBinary;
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

/// One WASI 0.3.2 package and its obligations: every function, wasi:http/handler#handle both ways, without
/// the `@unstable` clocks-timezone (Coverage.excludedAreUnstable).
struct PackageCount
{
    std::string_view prefix;     ///< The package's prefix of a bound path.
    std::size_t obligations = 0; ///< Its obligations.
};

/// The six packages Isoline serves, P14a's four and P14b's two: 128 obligations, all in scope.
constexpr auto PackageCounts = std::to_array<PackageCount>({
    { .prefix = "wasi:cli/", .obligations = 12 },
    { .prefix = "wasi:clocks/", .obligations = 6 },
    { .prefix = "wasi:filesystem/", .obligations = 26 },
    { .prefix = "wasi:http/", .obligations = 38 },
    { .prefix = "wasi:random/", .obligations = 5 },
    { .prefix = "wasi:sockets/", .obligations = 41 },
});

} // namespace

TEST_CASE("Coverage.linkerSatisfiesEveryImport")
{
    // Each dummy world imports every interface of what Isoline implements: P14a's WASI 0.3.2 packages, and
    // the 0.2.9 layer. The host's linker satisfies every import of each, by a definition or by types alone.
    // P14b's packages are CoverageHttp.linkerSatisfiesEveryImport's, in the binary that links wasi:http.
    namespace api = isoline::component::api;
    auto fixture = isoline::wasi::testing::WasiFixture {};
    auto host = isoline::wasi::WasiHost { fixture.services(), isoline::wasi::WasiLimits {} };
    auto linker = api::Linker { api::ComponentConfig {} };
    REQUIRE(host.define(linker).has_value());
    for (auto const world: { "p14a", "wasi029" })
        isoline::wasi::conformance::requireEveryImportSatisfied(linker, world);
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
    // The split (D11, D13): 128 obligations of WASI 0.3.2, over six packages (127 functions,
    // wasi:http/handler#handle both ways), and 33 of the 0.2.9 layer, which share 7 unversioned paths with
    // 0.3.2 (hence the WIT's 154).
    CHECK(fromWit.size() == 154);
    CHECK(current.size() == 128);
    CHECK(layer.size() == 33);
    // Every one of them is in scope (Task 18): each package's own count, and none outside the six.
    auto counted = std::size_t { 0 };
    for (auto const& package: PackageCounts)
    {
        auto const obligations = std::ranges::count_if(current, [&package](Obligation const& obligation) {
            return obligation.first.starts_with(package.prefix);
        });
        INFO(package.prefix);
        CHECK(static_cast<std::size_t>(obligations) == package.obligations);
        counted += static_cast<std::size_t>(obligations);
    }
    CHECK(counted == current.size());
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
        // A test of isoline_wasi_http_test is CoverageHttp.substitutesNameRealTests' to find.
        CHECK((row.binary != TestBinary::Wasi || names.contains(std::string { row.testName })));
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
