// SPDX-License-Identifier: Apache-2.0
// The mechanical 100 % check's static half for what P14b serves (Task 18), in isoline_wasi_http_test, the
// binary that links wasi:http's host: the host's linker, WASI and wasi:http defined, satisfies every import
// of the p14b dummy world (wasi:sockets and wasi:http), and the substitutes whose test is in this binary name
// real tests of it. Coverage_test.cpp is the rest, in isoline_wasi_test.

#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/interfaces/catch_interfaces_registry_hub.hpp>
#include <catch2/interfaces/catch_interfaces_testcase.hpp>

#include <set>
#include <string>

#include "DummyWorlds.hpp"
#include "Substitutes.hpp"
#include <isoline/component/api/Linker.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/http/HttpTestRig.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/policy/PolicedConnector.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

using isoline::wasi::conformance::Substitutes;
using isoline::wasi::conformance::TestBinary;

TEST_CASE("CoverageHttp.linkerSatisfiesEveryImport")
{
    namespace api = isoline::component::api;
    auto fixture = isoline::wasi::testing::WasiFixture {};
    auto const host = isoline::wasi::WasiHost { fixture.services(), isoline::wasi::WasiLimits {} };
    auto connector = isoline::wasi::http::testing::RefusingConnector {};
    auto refusals = isoline::wasi::policy::DialRefusals {};
    auto const http = isoline::wasi::http::WasiHttp {
        host, isoline::wasi::http::WasiHttpServices { .connector = connector, .refusals = refusals }
    };
    auto linker = api::Linker { api::ComponentConfig {} };
    REQUIRE(host.define(linker).has_value());
    REQUIRE(http.define(linker).has_value());
    // The handler a wasi:http/middleware imports: the forwarding one.
    REQUIRE(http.defineForwardingHandler(linker).has_value());
    isoline::wasi::conformance::requireEveryImportSatisfied(linker, "p14b");
}

TEST_CASE("CoverageHttp.substitutesNameRealTests")
{
    auto names = std::set<std::string> {};
    for (auto const& test: Catch::getRegistryHub().getTestCaseRegistry().getAllTests())
        names.insert(test.getTestCaseInfo().name);
    for (auto const& row: Substitutes)
        if (row.binary == TestBinary::WasiHttp)
        {
            INFO(row.function << " -> " << row.testName);
            CHECK(names.contains(std::string { row.testName }));
        }
}
