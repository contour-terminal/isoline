// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <ranges>
#include <string>
#include <vector>

#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/generator/TypeMapping.hpp>
#include <isoline/wit/testing/WitSources.hpp>

using namespace isoline::wit;
using namespace isoline::wit::generator;

TEST_CASE("TypeMapping.rowsComplete")
{
    REQUIRE(TypeMappingRows.size() == static_cast<std::size_t>(LastTypeKind) + 1);
    for (auto const& [index, row]: core::views::enumerate(TypeMappingRows))
        CHECK(static_cast<std::size_t>(row.kind) == static_cast<std::size_t>(index));
}

TEST_CASE("TypeMapping.deepTypeIterative")
{
    // A type nested 100 deep prints from the explicit stack: its text holds every level.
    auto text = std::string { "package a:b; interface i { type deep = " };
    for ([[maybe_unused]] auto const level: std::views::iota(0, 99))
        text += "list<";
    text += "u8";
    for ([[maybe_unused]] auto const level: std::views::iota(0, 99))
        text += ">";
    text += "; }";
    auto const packages = std::vector { testing::packageOf("a.wit", text) };
    auto const graph = resolve(packages, GateConfig {}, WitLimits {});
    REQUIRE(graph.has_value());
    auto const interface = graph->findInterface("a:b/i");
    REQUIRE(interface.has_value());
    auto const deep = graph->interfaceAt(*interface).types.front();
    auto const printer = TypePrinter { *graph, [](TypeId) { return std::string { "Named" }; } };
    auto const printed = printer.print(graph->typeAt(deep).children.front(), TypePosition::Result);
    REQUIRE(printed.has_value());
    CHECK(printed->starts_with("std::vector<std::vector<"));
    CHECK(printed->size()
          == (99 * std::string { "std::vector<>" }.size()) + std::string { "uint8_t" }.size());
}

TEST_CASE("TypeMapping.streamsByPosition")
{
    auto const packages = std::vector { testing::packageOf(
        "a.wit", "package a:b; interface i { f: func(s: stream<u8>) -> future<result<_, string>>; }") };
    auto const graph = resolve(packages, GateConfig {}, WitLimits {});
    REQUIRE(graph.has_value());
    auto const& function =
        graph->functionAt(graph->interfaceAt(*graph->findInterface("a:b/i")).functions.front());
    auto const printer = TypePrinter { *graph, [](TypeId) { return std::string { "Named" }; } };
    CHECK(printer.print(function.params.front().second, TypePosition::Parameter).value()
          == "::isoline::component::api::typed::PassedStream<uint8_t>");
    CHECK(printer.print(*function.result, TypePosition::Result).value()
          == "::isoline::component::api::HostFuture<std::expected<typed::Unit, std::string>>");
}
