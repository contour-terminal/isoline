// SPDX-License-Identifier: Apache-2.0
#pragma once
// The checked-in dummy worlds of the mechanical 100 % check (tests/wasi/worlds/make-dummy-worlds.sh), read
// from the source tree, and the component features they are loaded with: what Coverage_test.cpp and
// CoverageHttp_test.cpp share. Both binaries define ISOLINE_SOURCE_DIR.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/component/Features.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>

namespace isoline::wasi::conformance
{

/// The bytes of the checked-in dummy world @p name.
/// @return Them (REQUIREd to be readable).
[[nodiscard]] inline std::vector<std::byte> dummyWorld(std::string_view name)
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

/// Checks that @p linker satisfies every import of the dummy world @p name, by a definition or by types
/// alone.
/// @param linker The host's linker, every interface it serves defined.
/// @param name The dummy world.
inline void requireEveryImportSatisfied(component::api::Linker const& linker, std::string_view name)
{
    namespace api = component::api;
    auto harness = api::testing::ApiHarness {};
    auto const config = api::ComponentConfig {
        .features = component::runtime::testing::asyncOptions(isoline::api::ExecutionEngine::Reference)
                        .features.with(component::ComponentFeature::MoreAsyncBuiltins)
    };
    auto const component = harness.load(dummyWorld(name), config);
    auto const resolutions = linker.resolve(component);
    CHECK_FALSE(resolutions.empty());
    for (auto const& resolution: resolutions)
    {
        INFO(name << ": " << resolution.name);
        CHECK((std::holds_alternative<api::Satisfied>(resolution.outcome)
               || std::holds_alternative<api::SatisfiedByTypes>(resolution.outcome)));
    }
}

} // namespace isoline::wasi::conformance
