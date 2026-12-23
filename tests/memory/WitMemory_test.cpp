// SPDX-License-Identifier: Apache-2.0
// What reading WIT may make the host hold (P14a Task 20): resolving is linear in the source, and a graph of
// more packages than WitLimits::maxPackages is refused before any of the extra ones is read.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>

using isoline::testing::AllocationScope;
namespace wit = isoline::wit;

namespace
{

/// One package of one file, @p text.
[[nodiscard]] wit::PackageSource packageOf(std::string path, std::string text)
{
    return wit::PackageSource { .files = {
                                    wit::SourceFile { .path = std::move(path), .text = std::move(text) } } };
}

/// A package of records, each of eight fields of a few types, until its text holds at least @p bytes.
[[nodiscard]] std::string recordsOf(std::size_t bytes)
{
    auto text = std::string { "package fuzz:records;\n\ninterface records {\n" };
    for (auto const record: std::views::iota(std::size_t { 0 }))
    {
        if (text.size() >= bytes)
            break;
        text += std::format("  record r{} {{\n", record);
        for (auto const field: std::views::iota(0, 8))
            text += std::format("    f{}: {},\n", field, field % 2 == 0 ? "list<u32>" : "option<string>");
        text += "  }\n";
    }
    text += "}\n";
    return text;
}

/// The most resolving @p text held at once.
[[nodiscard]] std::size_t peakOfResolving(std::string text)
{
    auto const packages = std::vector { packageOf("records.wit", std::move(text)) };
    auto const scope = AllocationScope {};
    auto const graph = wit::resolve(packages, wit::GateConfig {}, wit::WitLimits {});
    REQUIRE(graph.has_value());
    return scope.peakBytes();
}

} // namespace

TEST_CASE("WitMemory.linearInSource")
{
    constexpr auto MiB = std::size_t { 1 } << 20U;
    auto const one = peakOfResolving(recordsOf(MiB));
    auto const two = peakOfResolving(recordsOf(2 * MiB));
    INFO(std::format("1 MiB of records peaks at {} bytes, 2 MiB at {}", one, two));
    REQUIRE(one > 0);
    CHECK(static_cast<double>(two) / static_cast<double>(one) <= 2.2);
}

TEST_CASE("WitMemory.manyPackagesRefused")
{
    auto const limits = wit::WitLimits {};
    auto packages = std::vector<wit::PackageSource> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, limits.maxPackages))
        packages.push_back(
            packageOf(std::format("p{}.wit", index), std::format("package fuzz:p{};\n", index)));
    // The one too many does not parse: were it read, its syntax error would be what the graph is refused for.
    packages.push_back(packageOf("extra.wit", "package fuzz:extra; this is no WIT"));
    auto const graph = wit::resolve(packages, wit::GateConfig {}, limits);
    REQUIRE_FALSE(graph.has_value());
    CHECK(graph.error().code == wit::WitErrorCode::TooManyPackages);
}
