// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <map>
#include <ranges>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// D25: x86-64 selects code by tier through the Requires sets of its selection rows, and nothing else asks
// which CPU features the target has: "no `if` on a feature anywhere in lowering". This scan reads the
// backend's sources and refuses a feature test in any file but the few whose job it is.

namespace
{

/// A directory of sources the scan reads, relative to the source tree, every file beneath it but the tests
/// (isTestSource()).
struct ScannedRoot
{
    std::string_view path; ///< The directory.
};

/// The x86-64 backend: Lowering, Target, the Encoder and the selector beside them. A backend that grows a
/// directory adds a row.
constexpr auto ScannedRoots = std::to_array<ScannedRoot>({
    { .path = "src/isoline/compiler/x86_64" },
});

/// One spelling of a feature test, whitespace removed: the code asks whether the target has a CPU feature.
struct FeatureTestSpelling
{
    std::string_view text; ///< What the code says, with no whitespace.
    std::string_view what; ///< What it asks.
};

/// Every spelling the scan refuses. A test of a single feature, of a named requirement set, or of the
/// target's feature set by any name ending in `features` (`_features`, `options.features`, …).
constexpr auto FeatureTestSpellings = std::to_array<FeatureTestSpelling>({
    { .text = "contains(CpuFeature::", .what = "one feature" },
    { .text = "contains(machine::CpuFeature::", .what = "one feature" },
    { .text = "contains(compiler::machine::CpuFeature::", .what = "one feature" },
    { .text = "containsAll(requirements::", .what = "a named requirement set" },
    { .text = "features.contains(", .what = "the target's features" },
    { .text = "features.containsAll(", .what = "the target's features" },
    { .text = "features.has(", .what = "the target's features" },
    { .text = "hasFeature(", .what = "a feature" },
});

/// A file allowed to test CPU features, and why.
struct PermittedFeatureTest
{
    std::string_view path;   ///< Relative to the source tree.
    std::string_view reason; ///< Why it is the selector's, or a table of requirement sets.
};

/// The files whose job is to match features against requirement sets (D25): the selector and the tables it
/// and the encoder interpret. Every other file of a scanned root tests none. A file that stops testing
/// features loses its row (the scan refuses a stale one), so this list stays the selector's exact extent.
constexpr auto PermittedFeatureTests = std::to_array<PermittedFeatureTest>({
    { .path = "src/isoline/compiler/x86_64/Selector.cpp",
      .reason = "the selector: a row applies when its Requires set is a subset of the target's features" },
    { .path = "src/isoline/compiler/x86_64/Selector.hpp",
      .reason =
          "the selector's static check that each vector-sequence row requires what its encoding needs" },
    { .path = "src/isoline/compiler/x86_64/VectorSequences.hpp",
      .reason = "VectorEncodingTable: the requirement set of each XMM encoding, the last one met chosen" },
    { .path = "src/isoline/compiler/x86_64/Registers.hpp",
      .reason = "FloatFileTable: the requirement set of each Float file, the last one met chosen (P5b D26)" },
    { .path = "src/isoline/compiler/x86_64/SimdTierTable.hpp",
      .reason = "SimdTierTable: the tiers tests mask the probe to, never consulted by selection" },
    { .path = "src/isoline/compiler/x86_64/ShufflePatterns.hpp",
      .reason =
          "selectShuffle(): ShufflePatternTable's Requires column, the selector's rule for i8x16.shuffle's "
          "rows (D12)" },
    { .path = "src/isoline/compiler/x86_64/RelaxedChoices.hpp",
      .reason =
          "productionRowOf(): the selector's rule restated, so that X64RelaxedChoiceTable's static check "
          "names the production row each tier selects (D14)" },
});

/// Where a file tests a feature: its line, and the spelling found there.
struct FeatureTest
{
    std::size_t line;      ///< One-based.
    std::string_view what; ///< What the spelling asks.
    std::string_view text; ///< The spelling.

    bool operator==(FeatureTest const&) const = default;
};

/// Every feature test in @p source, comments left out: its lines' code joined with no whitespace, so that a
/// test clang-format breaks over two lines is found too.
/// @param source A C++ source file's text.
/// @return Each test found, by the line it starts on.
[[nodiscard]] std::vector<FeatureTest> featureTestsIn(std::string_view source)
{
    auto code = std::string {};
    auto lineOf = std::vector<std::size_t> {}; // lineOf[i]: the line code[i] comes from.
    auto lines = std::istringstream { std::string { source } };
    auto line = std::string {};
    auto number = std::size_t { 0 };
    while (std::getline(lines, line))
    {
        ++number;
        auto const text = std::string_view { line }.substr(0, line.find("//"));
        for (auto const character: text)
            if (std::isspace(static_cast<unsigned char>(character)) == 0)
            {
                code += character;
                lineOf.push_back(number);
            }
    }
    auto found = std::vector<FeatureTest> {};
    for (auto const& spelling: FeatureTestSpellings)
    {
        auto at = code.find(spelling.text);
        while (at != std::string::npos)
        {
            found.push_back(FeatureTest { .line = lineOf[at], .what = spelling.what, .text = spelling.text });
            at = code.find(spelling.text, at + 1);
        }
    }
    std::ranges::stable_sort(found, {}, &FeatureTest::line);
    return found;
}

/// Whether @p path is a test's: a `_test` source, or one of a `testing` directory (the harnesses only tests
/// include, which ask the host's probe what it runs, not the target what to select).
[[nodiscard]] bool isTestSource(std::filesystem::path const& path)
{
    if (path.stem().string().ends_with("_test"))
        return true;
    for (auto const& part: path)
        if (part == "testing")
            return true;
    return false;
}

/// Every non-test C++ source beneath the scanned roots, relative to the source tree.
[[nodiscard]] std::vector<std::string> scannedSources()
{
    auto const tree = std::filesystem::path { ISOLINE_SOURCE_DIR };
    auto sources = std::vector<std::string> {};
    for (auto const& root: ScannedRoots)
        for (auto const& entry: std::filesystem::recursive_directory_iterator { tree / root.path })
        {
            auto const& path = entry.path();
            auto const extension = path.extension();
            if (!entry.is_regular_file() || isTestSource(path.lexically_relative(tree))
                || (extension != ".cpp" && extension != ".hpp" && extension != ".def"))
                continue;
            sources.push_back(path.lexically_relative(tree).generic_string());
        }
    std::ranges::sort(sources);
    return sources;
}

/// The text of @p path, relative to the source tree.
[[nodiscard]] std::string sourceText(std::string const& path)
{
    auto const file = std::ifstream { std::filesystem::path { ISOLINE_SOURCE_DIR } / path, std::ios::binary };
    REQUIRE(file.is_open());
    auto text = std::ostringstream {};
    text << file.rdbuf();
    return std::move(text).str();
}

} // namespace

TEST_CASE("X86_64Simd.featureTestScanFindsEachSpelling")
{
    // The scan's own decision, on text: each spelling is found, at the line it starts on, broken over lines
    // or not; one in a comment is not, nor a feature named without being tested.
    for (auto const& spelling: FeatureTestSpellings)
    {
        CAPTURE(spelling.text);
        auto const source = std::string { "int x;\nif (target." } + std::string { spelling.text } + "Avx))\n";
        CHECK(featureTestsIn(source)
              == std::vector { FeatureTest { .line = 2, .what = spelling.what, .text = spelling.text } });
    }
    CHECK(featureTestsIn("if (_features.containsAll(\n        requirements::Avx512))").size() == 2);
    CHECK(featureTestsIn("x = y.contains(\n    machine::CpuFeature::Gfni);").front().line == 1);
    CHECK(featureTestsIn("// features.contains(CpuFeature::Avx) is the selector's\n").empty());
    CHECK(featureTestsIn("auto const avx = CpuFeatures {}.with(CpuFeature::Avx);\n").empty());
}

TEST_CASE("X86_64Simd.noFeatureTestsOutsideTheSelector")
{
    // D25: the first row in table order whose Pattern matches and whose Requires set the target has is
    // selected, and that is the only way x86-64's code depends on a CPU feature. A Lowering, Target or
    // Encoder that asked the target for a feature would choose code no row names, which no tier test
    // reaches and no cache key accounts for (CpuFeatures.readByLoweringIsWhatSelectionRequires). Route it
    // through a row's Requires set instead.
    auto permitted = std::map<std::string_view, std::string_view> {};
    for (auto const& row: PermittedFeatureTests)
        CHECK(permitted.emplace(row.path, row.reason).second);
    auto const sources = scannedSources();
    REQUIRE(sources.size() > 10);
    auto testing = std::set<std::string> {};
    for (auto const& path: sources)
    {
        auto const found = featureTestsIn(sourceText(path));
        if (found.empty())
            continue;
        testing.insert(path);
        if (permitted.contains(path))
            continue;
        for (auto const& test: found)
        {
            INFO(path << ":" << test.line << " tests " << test.what << " (" << test.text
                      << "); select through a Selection.def row's Requires set instead");
            CHECK(false);
        }
    }
    // A permitted file that tests no feature any more is a stale row: the list names the selector exactly.
    for (auto const& row: PermittedFeatureTests)
    {
        INFO(row.path << ": permitted, for " << row.reason << ", but tests no feature");
        CHECK(std::ranges::contains(sources, row.path));
        CHECK(testing.contains(std::string { row.path }));
    }
}
