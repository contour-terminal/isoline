// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string_view>

#include <isoline/wit/Version.hpp>
#include <isoline/wit/WitError.hpp>

using isoline::wit::parseVersion;
using isoline::wit::toString;
using isoline::wit::Version;
using isoline::wit::WitErrorCode;

TEST_CASE("Version.semverRules")
{
    for (auto const text: { "0.3.2",
                            "1.0.0-rc.1+b",
                            "0.3.0-rc-2025-09-16",
                            "1.2.3-0",
                            "1.2.3-alpha.0.x",
                            "1.2.3+001",
                            "1.2.3--",
                            "18446744073709551615.0.0" })
    {
        INFO(text);
        auto const version = parseVersion(text);
        REQUIRE(version.has_value());
        CHECK(toString(*version) == text);
    }
    for (auto const text: { "01.0.0",
                            "1.0",
                            "1.0.0-",
                            "1.0.0+",
                            "1.0.0.0",
                            "1..0",
                            "",
                            "-rc",
                            "1.0.0-01",
                            "1.0.0-a..b",
                            "1.0.0+a..b",
                            "1.0.0-a_b",
                            "a.b.c",
                            "18446744073709551616.0.0",
                            "1.0.0." })
    {
        INFO(text);
        auto const version = parseVersion(text);
        REQUIRE_FALSE(version.has_value());
        CHECK(version.error().code == WitErrorCode::InvalidVersion);
        CHECK(version.error().subject == text);
    }
}

TEST_CASE("Version.fields")
{
    auto const version = parseVersion("0.3.0-rc-2025-09-16+build.7");
    REQUIRE(version.has_value());
    CHECK(
        *version
        == Version { .major = 0, .minor = 3, .patch = 0, .prerelease = "rc-2025-09-16", .build = "build.7" });
    auto const plain = parseVersion("12.34.56");
    REQUIRE(plain.has_value());
    CHECK(plain->major == 12);
    CHECK(plain->minor == 34);
    CHECK(plain->patch == 56);
    CHECK(plain->prerelease.empty());
    CHECK(plain->build.empty());
    CHECK(*parseVersion("0.3.2") < *parseVersion("0.3.10"));
}
