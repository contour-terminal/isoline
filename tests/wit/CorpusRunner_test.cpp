// SPDX-License-Identifier: Apache-2.0
// The wit-parser ui corpus (P14a Task 5): every test MANIFEST names that must resolve resolves, its worlds'
// entries as wit-parser's .wit.json lists them, and every parse-fail test is refused, but for the SkipReasons
// rows.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "SkipReasons.hpp"
#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/Version.hpp>
#include <isoline/wit/testing/WitSources.hpp>

namespace
{

using namespace isoline::wit;
using isoline::wit::testing::SkipRows;

/// What a corpus test must do.
enum class Expectation : uint8_t
{
    Refused,  ///< A parse-fail test.
    Resolves, ///< Any other.
};

/// One test of MANIFEST, with its expected world lines, each `<world> <entry>`, sorted.
struct CorpusTest
{
    std::string name;
    Expectation expectation = Expectation::Refused;
    std::vector<std::string> worlds;
};

[[nodiscard]] std::filesystem::path corpusRoot()
{
    return std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "wit" / "corpus";
}

/// MANIFEST's tests, in its order.
[[nodiscard]] std::vector<CorpusTest> readManifest()
{
    auto tests = std::vector<CorpusTest> {};
    auto stream = std::istringstream { isoline::wit::testing::readSourceFile(corpusRoot() / "MANIFEST") };
    auto world = std::string {};
    auto line = std::string {};
    while (std::getline(stream, line))
    {
        if (line.empty() || line.starts_with('#'))
            continue;
        auto const space = line.find(' ');
        auto const word = std::string_view { line }.substr(0, space);
        auto const rest = line.substr(space + 1);
        if (word == "pass" || word == "fail")
            tests.push_back(
                CorpusTest { .name = rest,
                             .expectation = word == "pass" ? Expectation::Resolves : Expectation::Refused,
                             .worlds = {} });
        else if (word == "world")
        {
            world = rest;
            tests.back().worlds.push_back(world);
        }
        else
            tests.back().worlds.push_back(std::format("{} {}", world, line));
    }
    for (auto& test: tests)
        std::ranges::sort(test.worlds);
    return tests;
}

/// A package of every .wit file directly in @p directory, read in name order.
[[nodiscard]] PackageSource packageOfDirectory(std::filesystem::path const& directory)
{
    return isoline::wit::testing::packageDirectory(directory);
}

/// A test's packages, as wit-parser's push_path() reads them: a file is one source; a directory's .wit files
/// are one, and each entry of its deps/ one more (a directory's .wit files, or a .wit file).
/// @return Them; none when the test's input is not WIT text (it was not imported).
[[nodiscard]] std::optional<std::vector<PackageSource>> packagesOf(std::string const& name)
{
    auto const path = corpusRoot() / "ui" / name;
    if (!std::filesystem::exists(path))
        return std::nullopt;
    if (!std::filesystem::is_directory(path))
        return std::vector<PackageSource> { isoline::wit::testing::packageOf(
            name, isoline::wit::testing::readSourceFile(path)) };
    auto packages = std::vector<PackageSource> { packageOfDirectory(path) };
    auto const deps = path / "deps";
    if (!std::filesystem::is_directory(deps))
        return packages;
    auto entries = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::directory_iterator { deps })
        entries.push_back(entry.path());
    std::ranges::sort(entries);
    for (auto const& entry: entries)
    {
        if (std::filesystem::is_directory(entry))
            packages.push_back(packageOfDirectory(entry));
        else if (entry.extension() == ".wit")
            packages.push_back(isoline::wit::testing::packageOf(
                entry.filename().generic_string(), isoline::wit::testing::readSourceFile(entry)));
    }
    return packages;
}

[[nodiscard]] std::string packageText(PackageName const& package)
{
    auto text = package.packageNamespace + ":" + package.name;
    if (package.version)
        text += "@" + toString(*package.version);
    return text;
}

[[nodiscard]] std::string_view kindText(EntryKind kind)
{
    switch (kind)
    {
        case EntryKind::Interface: return "interface";
        case EntryKind::Function: return "function";
        case EntryKind::Type: return "type";
    }
    return "?";
}

/// The names wit-parser gives the functions of @p type when it is a resource a world defines, under the
/// world's name @p name for it (an include may rename it): `[constructor]r`, `[method]r.m`, `[static]r.f`.
[[nodiscard]] std::vector<std::string> resourceFunctionNames(Resolve const& resolve,
                                                             TypeId type,
                                                             std::string const& name)
{
    auto const& resource = resolve.typeAt(type);
    auto names = std::vector<std::string> {};
    if (resource.kind != TypeKind::Resource || !resource.world)
        return names;
    for (auto const id: resource.functions)
    {
        auto const& function = resolve.functionAt(id);
        switch (function.kind)
        {
            case ast::FunctionKind::Constructor: names.push_back("[constructor]" + name); break;
            case ast::FunctionKind::Method: names.push_back("[method]" + name + "." + function.name); break;
            case ast::FunctionKind::Static: names.push_back("[static]" + name + "." + function.name); break;
            case ast::FunctionKind::Freestanding: break;
        }
    }
    return names;
}

/// The reader's world lines of @p resolve, as MANIFEST spells them, sorted.
[[nodiscard]] std::vector<std::string> worldLinesOf(Resolve const& resolve)
{
    auto lines = std::vector<std::string> {};
    for (auto const id: std::views::iota(WorldId { 0 }, static_cast<WorldId>(resolve.worldCount())))
    {
        auto const& world = resolve.worldAt(id);
        auto const head = packageText(world.package) + "/" + world.name;
        lines.push_back(head);
        for (auto const& entry: world.entries)
        {
            auto const direction = entry.direction == Direction::Import ? "import" : "export";
            if (auto const* const plain = std::get_if<PlainName>(&entry.key))
            {
                // wit-parser lists a world's own resource's functions as the world's functions.
                if (entry.item.kind == EntryKind::Type)
                    for (auto const& name: resourceFunctionNames(resolve, entry.item.id, plain->name))
                        lines.push_back(std::format("{} {} name {} function", head, direction, name));
                lines.push_back(
                    std::format("{} {} name {} {}", head, direction, plain->name, kindText(entry.item.kind)));
                continue;
            }
            auto const& interface = resolve.interfaceAt(std::get<InterfaceId>(entry.key));
            auto const package = interface.package ? packageText(*interface.package) : std::string {};
            lines.push_back(std::format("{} {} interface {}/{}", head, direction, package, interface.name));
        }
    }
    std::ranges::sort(lines);
    return lines;
}

/// What running @p test gave: empty when it did as MANIFEST says, else why not.
[[nodiscard]] std::string run(CorpusTest const& test)
{
    auto const packages = packagesOf(test.name);
    if (!packages)
        return "its input is not WIT text";
    auto const resolved = resolve(*packages, GateConfig { .enabledFeatures = { "active" } }, WitLimits {});
    if (test.expectation == Expectation::Refused)
        return resolved.has_value() ? "resolved, but must be refused" : std::string {};
    if (!resolved.has_value())
        return std::format("refused: {} {}:{}:{} `{}`",
                           messageOf(resolved.error().code),
                           resolved.error().file,
                           resolved.error().position.line,
                           resolved.error().position.column,
                           resolved.error().subject);
    auto const actual = worldLinesOf(*resolved);
    if (actual == test.worlds)
        return {};
    auto missing = std::vector<std::string> {};
    std::ranges::set_difference(test.worlds, actual, std::back_inserter(missing));
    auto extra = std::vector<std::string> {};
    std::ranges::set_difference(actual, test.worlds, std::back_inserter(extra));
    auto text = std::string { "worlds differ:" };
    for (auto const& line: missing)
        text += "\n    missing " + line;
    for (auto const& line: extra)
        text += "\n    extra   " + line;
    return text;
}

[[nodiscard]] bool isSkipped(std::string_view test)
{
    return std::ranges::any_of(SkipRows, [&](auto const& row) { return row.test == test; });
}

} // namespace

TEST_CASE("WitCorpus.uiFilesResolve")
{
    auto const tests = readManifest();
    REQUIRE(tests.size() > 250);
    auto failures = std::vector<std::string> {};
    auto stale = std::vector<std::string> {};
    for (auto const& test: tests)
    {
        auto const outcome = run(test);
        if (isSkipped(test.name))
        {
            if (outcome.empty())
                stale.push_back(test.name);
            continue;
        }
        if (!outcome.empty())
            failures.push_back(test.name + ": " + outcome);
    }
    for (auto const& failure: failures)
        UNSCOPED_INFO(failure);
    CHECK(failures.empty());
    for (auto const& name: stale)
        UNSCOPED_INFO("stale skip row: " << name);
    CHECK(stale.empty());
}

TEST_CASE("WitCorpus.skipReasonsAreRows")
{
    auto const tests = readManifest();
    auto names = std::set<std::string> {};
    for (auto const& test: tests)
        names.insert(test.name);
    auto previous = std::string_view {};
    for (auto const& row: SkipRows)
    {
        INFO(row.test);
        CHECK(names.contains(std::string { row.test }));
        CHECK_FALSE(row.detail.empty());
        CHECK(previous < row.test);
        previous = row.test;
    }
}
