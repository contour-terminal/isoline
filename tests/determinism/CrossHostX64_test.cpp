// SPDX-License-Identifier: Apache-2.0
// Cross-host determinism of x86-64's code: the SHA-256 of the CompiledCode (compiler::testing::digestOf()) of
// every spec binary, compiled for x86-64 under each OS ABI row in both execution modes, equals the golden
// tests/determinism/x64-<row>.sha256 on every host that builds the compiler: Linux (libstdc++), macOS
// (libc++, under arm64 too, since the x86-64 backend compiles on every host) and Windows (MSVC STL). The
// goldens were generated on x86-64 Linux. A difference is code that depends on the host it was compiled on:
// an order taken from pointers or a hash, a float the host's compiler contracted or rounded differently, the
// C++ library's unspecified choices (std::sort's order of equal elements). Regenerate the goldens, after a
// change that is meant to change x86-64's code, with ISOLINE_WRITE_CROSSHOST_GOLDEN=1.

#include <core/Environment.hpp>
#include <core/Sha256.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory_resource>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "GoldenMatrix.hpp"
#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/testing/CodeDigest.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace
{

using isoline::compiler::machine::OperatingSystemAbi;
using isoline::goldens::BaselineConfig;
using isoline::goldens::CorpusBinary;
using isoline::goldens::GoldenBounds;
using isoline::goldens::GoldenConfig;
using isoline::goldens::GoldenLane;
using isoline::goldens::readText;
using isoline::runtime::ExecutionMode;

/// One golden: the OS ABI and the configuration x86-64's code is compiled under, the file its digests are
/// checked in as, and the lane it runs in.
struct GoldenRow
{
    OperatingSystemAbi abi;               ///< The OS ABI row.
    std::string_view file;                ///< Its golden, under tests/determinism.
    GoldenConfig config = BaselineConfig; ///< The configuration.
    GoldenLane lane = GoldenLane::Quick;  ///< The lane its ctest entry runs in.
};

/// The SIMD tier of SimdTierTable named @p name.
[[nodiscard]] consteval isoline::compiler::machine::CpuFeatures tierNamed(std::string_view name)
{
    return std::ranges::find(
               isoline::compiler::x86_64::SimdTierTable, name, &isoline::compiler::x86_64::SimdTierRow::name)
        ->features;
}

/// Every golden. The quick lane's are the OS ABI rows of the baseline. The matrix rows compile under System
/// V: each SIMD tier of SimdTierTable alone; the scalar features with GFNI's legacy form; AVX2 with GFNI's
/// VEX form and AVX-VNNI; the reference machine's features (Zen 5 reports every x86-64 feature) under each
/// bounds layout the benchmarks run; and the baseline without the Spectre guard, and with the observer polls.
constexpr auto GoldenRows = [] {
    using enum isoline::compiler::machine::CpuFeature;
    constexpr auto Scalar =
        isoline::compiler::machine::CpuFeatures {}.with(Popcnt).with(Lzcnt).with(Bmi1).with(Bmi2);
    constexpr auto Zen5 = isoline::goldens::everyFeatureOf(isoline::compiler::machine::Architecture::X64);
    constexpr auto Matrix = GoldenLane::Matrix;
    // Positional rows: MSVC refuses designated initializers in a braced list within a lambda.
    return std::to_array<GoldenRow>({
        { OperatingSystemAbi::SystemV, "x64-systemv.sha256", BaselineConfig, GoldenLane::Quick },
        { OperatingSystemAbi::Windows, "x64-windows.sha256", BaselineConfig, GoldenLane::Quick },
        { OperatingSystemAbi::SystemV, "x64-ssse3.sha256", { tierNamed("SSSE3") }, Matrix },
        { OperatingSystemAbi::SystemV, "x64-sse4.1.sha256", { tierNamed("SSE4.1") }, Matrix },
        { OperatingSystemAbi::SystemV, "x64-sse4.2.sha256", { tierNamed("SSE4.2") }, Matrix },
        { OperatingSystemAbi::SystemV, "x64-avx2.sha256", { tierNamed("AVX2") }, Matrix },
        { OperatingSystemAbi::SystemV, "x64-avx512.sha256", { tierNamed("AVX-512") }, Matrix },
        { OperatingSystemAbi::SystemV, "x64-avx512-full.sha256", { tierNamed("AVX-512 full") }, Matrix },
        { OperatingSystemAbi::SystemV, "x64-scalar-gfni.sha256", { Scalar.with(Gfni) }, Matrix },
        { OperatingSystemAbi::SystemV,
          "x64-avx2-gfni-avxvnni.sha256",
          { tierNamed("AVX2").with(Gfni).with(AvxVnni) },
          Matrix },
        { OperatingSystemAbi::SystemV, "x64-zen5.sha256", { Zen5 }, Matrix },
        { OperatingSystemAbi::Windows, "x64-windows-zen5.sha256", { Zen5 }, Matrix },
        { OperatingSystemAbi::SystemV,
          "x64-zen5-guard-parity.sha256",
          { Zen5, GoldenBounds::WasmtimeParity },
          Matrix },
        { OperatingSystemAbi::SystemV,
          "x64-zen5-guard-capped.sha256",
          { Zen5, GoldenBounds::Capped },
          Matrix },
        { OperatingSystemAbi::SystemV,
          "x64-spectre-off.sha256",
          { {}, GoldenBounds::Explicit, isoline::compiler::SpectreGuard::Disabled },
          Matrix },
        { OperatingSystemAbi::SystemV,
          "x64-polls.sha256",
          { {},
            GoldenBounds::Explicit,
            isoline::compiler::SpectreGuard::Enabled,
            isoline::compiler::ObserverPolls::Emitted },
          Matrix },
    });
}();

/// The modes each binary is compiled in, in the order their digests enter its line's.
constexpr auto Modes = std::to_array({ ExecutionMode::Production, ExecutionMode::Deterministic });

/// The source tree's root.
[[nodiscard]] std::filesystem::path sourceDirectory()
{
    return std::filesystem::path { ISOLINE_SOURCE_DIR };
}

/// The digest line of @p bytes compiled for x86-64 under @p abi and @p golden: the SHA-256 of its
/// CompiledCode digests in Modes' order, compiled for @p features, or `refused <code>` where the compiler
/// refuses it (a deferred feature); none for a binary that does not validate, which no row compiles.
[[nodiscard]] std::optional<std::string> digestLineOf(
    std::span<std::byte const> bytes,
    OperatingSystemAbi abi,
    GoldenConfig const& golden = BaselineConfig,
    isoline::FeatureSet features = isoline::compiler::compiledFeatures(),
    isoline::compiler::testing::ExceptionRecords records = isoline::compiler::testing::ExceptionRecords::Kept)
{
    auto const module = isoline::goldens::loadForGolden(bytes);
    if (!module)
        return std::nullopt;
    auto hasher = core::Sha256 {};
    for (auto const mode: Modes)
    {
        auto const config = isoline::goldens::compileConfigOf(
            isoline::compiler::machine::Architecture::X64, abi, mode, golden, features);
        auto const target = isoline::compiler::x86_64::X64Target::create(config.target);
        REQUIRE(target.has_value());
        auto arena =
            isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
        auto const cancellation = isoline::compiler::CompileCancellation {};
        auto const compiled =
            isoline::compiler::Compiler { config, *target, arena, cancellation }.compile(**module, {});
        if (!compiled)
            return std::format("refused {}", std::to_underlying(compiled.error().code));
        hasher.update(isoline::compiler::testing::digestOf(
            records == isoline::compiler::testing::ExceptionRecords::Stripped
                ? isoline::compiler::testing::withoutExceptionRecords(*compiled)
                : *compiled));
    }
    return isoline::compiler::testing::hexOf(hasher.finish());
}

/// The golden text of @p binaries under @p abi and @p golden: one `<digest line>  <name>` line per binary
/// that validates. Each binary is compiled for @p features: compiledFeatures() for the goldens (the default).
[[nodiscard]] std::string goldenTextOf(
    std::span<CorpusBinary const> binaries,
    OperatingSystemAbi abi,
    GoldenConfig const& golden = BaselineConfig,
    isoline::FeatureSet features = isoline::compiler::compiledFeatures(),
    isoline::compiler::testing::ExceptionRecords records = isoline::compiler::testing::ExceptionRecords::Kept)
{
    auto text = std::string {};
    for (auto const& binary: binaries)
        if (auto const line = digestLineOf(binary.bytes, abi, golden, features, records))
            std::format_to(std::back_inserter(text), "{}  {}\n", *line, binary.name);
    return text;
}

/// The name of @p row's ctest entry: its file without `x64-` and `.sha256`.
[[nodiscard]] std::string_view entryNameOf(GoldenRow const& row)
{
    auto name = row.file;
    name.remove_prefix(std::string_view { "x64-" }.size());
    name.remove_suffix(std::string_view { ".sha256" }.size());
    return name;
}

/// The rows this ctest entry checks: the one ISOLINE_CROSSHOST_ROW names by its file, which CMake sets per
/// entry so that the rows run side by side, or every row when it is unset.
[[nodiscard]] std::vector<GoldenRow> rowsOfThisEntry()
{
    auto const named = core::LiveEnvironment {}.get("ISOLINE_CROSSHOST_ROW");
    auto rows = std::vector<GoldenRow> {};
    for (auto const& row: GoldenRows)
        if (!named || *named == row.file)
            rows.push_back(row);
    REQUIRE_FALSE(rows.empty());
    return rows;
}

/// The first line of @p actual that differs from @p expected's, with its golden counterpart; empty when none.
[[nodiscard]] std::string firstDifference(std::string_view actual, std::string_view expected)
{
    auto const mismatch = std::ranges::mismatch(actual, expected);
    auto const at = static_cast<std::size_t>(mismatch.in1 - actual.begin());
    if (at == actual.size() && at == expected.size())
        return {};
    auto const lineOf = [at](std::string_view text) {
        auto const start = at > 0 ? text.rfind('\n', at - 1) : std::string_view::npos;
        auto const from = start == std::string_view::npos ? 0 : start + 1;
        return text.substr(from, text.find('\n', from) - from);
    };
    return std::format("got `{}`, golden `{}`", lineOf(actual), lineOf(expected));
}

} // namespace

TEST_CASE("CrossHost.x64CodeIsIdenticalOnEveryHost")
{
    auto const binaries = isoline::goldens::corpusBinaries(sourceDirectory());
    REQUIRE(binaries.size() > 1'000);
    auto const writes =
        core::LiveEnvironment {}.get("ISOLINE_WRITE_CROSSHOST_GOLDEN") == std::optional<std::string> { "1" };
    for (auto const& row: rowsOfThisEntry())
    {
        INFO(row.file);
        auto const path = sourceDirectory() / "tests" / "determinism" / row.file;
        auto const text = goldenTextOf(binaries, row.abi, row.config);
        if (writes)
        {
            auto file = std::ofstream { path, std::ios::binary };
            file << text;
            REQUIRE(file.good());
            continue;
        }
        auto const golden = readText(path);
        INFO(firstDifference(text, golden));
        CHECK(text == golden);
    }
}

TEST_CASE("Compiler.p5CorpusIsByteIdenticalAtAll")
{
    // P5b Task 5: the whole codegen corpus, every spec binary, compiled for x86-64 with every feature the
    // compiler's plans compile (plannedFeatures(): FeatureSet::all(), threads compiled since P21b, GC being
    // no Feature before P20), produces today's exact bytes, the golden x64-systemv.sha256 that
    // compiledFeatures() produces. What a feature adds to code (the context slot of a cross-instance tail
    // call) is added only where a module uses it, never because the configuration names it. Exception
    // handling is the one feature whose configuration changes every module's code (P5b Decisions D6, D15,
    // D17), and it is compiled since P5b-b, so the golden holds it too: its site tables come with every call
    // of compiled code, and its exits with every stub call that may unwind, CallHost among them. Its site
    // tables are records only, which StackMaps.noTablesWithoutExceptionHandling pins; its exits are code,
    // which X86_64Exceptions.stubExitRecordsFrameAndReturn pins.
    // ctest runs the corpus in parts (ISOLINE_CROSSHOST_PART), each held to its own lines of the golden.
    auto const part = isoline::goldens::givenCorpusPart();
    REQUIRE(part.has_value());
    auto corpus = isoline::goldens::corpusBinaries(sourceDirectory());
    REQUIRE(corpus.size() > 1'000);
    auto const whole = readText(sourceDirectory() / "tests" / "determinism" / "x64-systemv.sha256");
    CHECK(isoline::goldens::strayGoldenLine(whole, corpus) == std::nullopt);
    auto const binaries = isoline::goldens::partOf(std::move(corpus), *part);
    STATIC_REQUIRE(isoline::compiler::plannedFeatures() == isoline::FeatureSet::all());
    auto const text = goldenTextOf(binaries,
                                   OperatingSystemAbi::SystemV,
                                   BaselineConfig,
                                   isoline::compiler::plannedFeatures(),
                                   isoline::compiler::testing::ExceptionRecords::Kept);
    auto const golden = isoline::goldens::goldenLinesOf(whole, binaries);
    REQUIRE_FALSE(golden.empty());
    INFO(firstDifference(text, golden));
    CHECK(text == golden);
}

TEST_CASE("CrossHost.x64EveryGoldenHasAnEntry")
{
    // CMake's isolineCrossHostX64Rows and isolineCrossHostX64MatrixRows (ISOLINE_CROSSHOST_ENTRIES, the row
    // names of both lanes joined by commas, the quick lane's first) give every golden a ctest entry of its
    // own: a row added here without one would never be checked.
    auto const entries = core::LiveEnvironment {}.get("ISOLINE_CROSSHOST_ENTRIES");
    if (!entries)
        SKIP("not run by ctest");
    auto expected = std::string {};
    for (auto const lane: { GoldenLane::Quick, GoldenLane::Matrix })
        for (auto const& row: GoldenRows)
            if (row.lane == lane)
                std::format_to(
                    std::back_inserter(expected), "{}{}", expected.empty() ? "" : ",", entryNameOf(row));
    CHECK(*entries == expected);
}

TEST_CASE("CrossHost.x64EverySelectionRowIsInAGolden")
{
    // Every row of x86-64's selection table applies under some golden's CPU features: a row that needs a
    // feature no golden turns on would change its code unseen (#534).
    for (auto const& selection: isoline::compiler::x86_64::SelectionTable)
    {
        INFO(selection.name);
        CHECK(std::ranges::any_of(GoldenRows, [&](GoldenRow const& row) {
            return row.config.cpu.containsAll(selection.requirement);
        }));
    }
}

TEST_CASE("CrossHost.x64GoldensAreConsistent")
{
    // Every golden's features are x86-64's and imply what they need, so its target is created as configured;
    // no two goldens compile alike; and the quick lane's are the OS ABI rows of the baseline.
    for (auto const& row: GoldenRows)
    {
        INFO(row.file);
        CHECK(isoline::compiler::machine::extendsOnly(row.config.cpu,
                                                      isoline::compiler::machine::Architecture::X64));
        CHECK(isoline::compiler::machine::missingImplications(row.config.cpu)
              == isoline::compiler::machine::CpuFeatures {});
        CHECK((row.lane == GoldenLane::Quick) == (row.config == BaselineConfig));
        CHECK(std::ranges::count_if(
                  GoldenRows,
                  [&](GoldenRow const& other) { return other.abi == row.abi && other.config == row.config; })
              == 1);
    }
}
