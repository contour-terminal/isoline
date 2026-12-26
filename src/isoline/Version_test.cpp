// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>

#include <isoline/Version.hpp>

TEST_CASE("Version.isSemantic")
{
    // A constant expression, and a function a run-time caller may call as well.
    static_assert(isoline::version().major == 1);
    // Through a volatile pointer, so that the call runs rather than folds into a constant.
    auto* volatile versionOf = &isoline::version;
    auto const v = versionOf();
    CHECK(v.major == 1);
    CHECK(v.minor == 0);
    CHECK(v.patch == 0);
    CHECK(v.prerelease == "beta.1");
    CHECK(v.text == "1.0.0-beta.1");
}

TEST_CASE("Version.textIsTheNumbersAndThePrerelease")
{
    // The text is what a tag (without its `v`) and `isoline --version` spell, built from the parts.
    auto const v = isoline::version();
    auto const numbers = std::format("{}.{}.{}", v.major, v.minor, v.patch);
    CHECK(v.text == (v.prerelease.empty() ? numbers : std::format("{}-{}", numbers, v.prerelease)));
}
