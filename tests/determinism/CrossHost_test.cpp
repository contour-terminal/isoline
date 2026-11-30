// SPDX-License-Identifier: Apache-2.0
// Cross-host determinism of arm64's code: the SHA-256 of the CompiledCode (compiler::testing::digestOf()) of
// every spec binary, compiled for arm64 under each OS ABI row in both execution modes, equals the golden
// tests/determinism/arm64-<row>.sha256 on every host that builds the compiler: x86-64 Linux (libstdc++),
// arm64 Linux, macOS (libc++) and Windows (MSVC STL), natively or under an emulator. The goldens were
// generated on x86-64. A difference is code that depends on the host it was compiled on: an order taken from
// pointers or a hash, a float the host's compiler contracted or rounded differently, the C++ library's
// unspecified choices (std::sort's order of equal elements). Regenerate the goldens, after a change that is
// meant to change arm64's code, with ISOLINE_WRITE_CROSSHOST_GOLDEN=1.

#include <core/Environment.hpp>
#include <core/Sha256.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cfenv>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/testing/CodeDigest.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/testing/FloatEnvironment.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace
{

using isoline::compiler::machine::OperatingSystemAbi;
using isoline::runtime::ExecutionMode;

/// One golden: the OS ABI row arm64's code is compiled under, and the file its digests are checked in as.
struct GoldenRow
{
    OperatingSystemAbi abi; ///< The row.
    std::string_view file;  ///< Its golden, under tests/determinism.
};

/// Every arm64 OS ABI row, one golden each.
constexpr auto GoldenRows = std::to_array<GoldenRow>({
    { .abi = OperatingSystemAbi::SystemV, .file = "arm64-linux.sha256" },
    { .abi = OperatingSystemAbi::Apple, .file = "arm64-apple.sha256" },
    { .abi = OperatingSystemAbi::Windows, .file = "arm64-windows.sha256" },
});

/// The modes each binary is compiled in, in the order their digests enter its line's.
constexpr auto Modes = std::to_array({ ExecutionMode::Production, ExecutionMode::Deterministic });

/// The source tree's root.
[[nodiscard]] std::filesystem::path sourceDirectory()
{
    return std::filesystem::path { ISOLINE_SOURCE_DIR };
}

/// The text of @p path, read whole; empty where it cannot be read.
[[nodiscard]] std::string readText(std::filesystem::path const& path)
{
    auto error = std::error_code {};
    auto const size = std::filesystem::file_size(path, error);
    if (error)
        return {};
    auto text = std::string(static_cast<std::size_t>(size), '\0');
    auto file = std::ifstream { path, std::ios::binary };
    file.read(text.data(), static_cast<std::streamsize>(text.size()));
    return file ? text : std::string {};
}

/// One spec binary: where it is, relative to tests/spec with '/' separators, and what it holds.
struct SpecBinary
{
    std::string name;             ///< Its path under tests/spec.
    std::vector<std::byte> bytes; ///< Its bytes.
};

/// Every committed spec binary, in name order.
[[nodiscard]] std::vector<SpecBinary> specBinaries()
{
    auto const root = sourceDirectory() / "tests" / "spec";
    auto binaries = std::vector<SpecBinary> {};
    for (auto const& entry: std::filesystem::recursive_directory_iterator { root })
    {
        if (!entry.is_regular_file() || entry.path().extension() != ".wasm")
            continue;
        auto const text = readText(entry.path());
        auto bytes = std::vector<std::byte>(text.size());
        std::ranges::transform(text, bytes.begin(), [](char const c) { return static_cast<std::byte>(c); });
        binaries.push_back(SpecBinary { .name = entry.path().lexically_relative(root).generic_string(),
                                        .bytes = std::move(bytes) });
    }
    std::ranges::sort(binaries, {}, &SpecBinary::name);
    return binaries;
}

/// The digest line of @p bytes compiled for arm64 under @p abi: the SHA-256 of its CompiledCode's digests
/// in Modes' order, or `refused <code>` where the compiler refuses it (a deferred feature); none for a
/// binary that does not validate, which no row compiles.
[[nodiscard]] std::optional<std::string> digestLineOf(std::span<std::byte const> bytes,
                                                      OperatingSystemAbi abi)
{
    auto const module = isoline::validate::ValidatedModule::load(
        bytes, isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    if (!module)
        return std::nullopt;
    auto hasher = core::Sha256 {};
    for (auto const mode: Modes)
    {
        auto const config = isoline::compiler::CompileConfig {
            isoline::compiler::machine::TargetDescription {
                .architecture = isoline::compiler::machine::Architecture::Arm64, .abi = abi, .features = {} },
            mode
        };
        auto const target = isoline::compiler::arm64::Arm64Target::create(config.target);
        REQUIRE(target.has_value());
        auto arena =
            isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
        auto const cancellation = isoline::compiler::CompileCancellation {};
        auto const compiled =
            isoline::compiler::Compiler { config, *target, arena, cancellation }.compile(**module);
        if (!compiled)
            return std::format("refused {}", std::to_underlying(compiled.error().code));
        hasher.update(isoline::compiler::testing::digestOf(*compiled));
    }
    return isoline::compiler::testing::hexOf(hasher.finish());
}

/// The golden text of @p binaries under @p abi: one `<digest line>  <name>` line per binary that validates.
[[nodiscard]] std::string goldenTextOf(std::span<SpecBinary const> binaries, OperatingSystemAbi abi)
{
    auto text = std::string {};
    for (auto const& binary: binaries)
        if (auto const line = digestLineOf(binary.bytes, abi))
            std::format_to(std::back_inserter(text), "{}  {}\n", *line, binary.name);
    return text;
}

/// The golden file of @p row.
[[nodiscard]] std::filesystem::path goldenPathOf(GoldenRow const& row)
{
    return sourceDirectory() / "tests" / "determinism" / row.file;
}

/// The lines of @p text.
[[nodiscard]] std::vector<std::string_view> linesOf(std::string_view text)
{
    auto lines = std::vector<std::string_view> {};
    for (auto const line: std::views::split(text, '\n'))
        if (!line.empty())
            lines.emplace_back(line.begin(), line.end());
    return lines;
}

/// Checks @p actual against the golden @p expected line by line, naming the first lines that differ.
void requireGolden(std::string_view actual, std::string_view expected, std::string_view file)
{
    auto const actualLines = linesOf(actual);
    auto const expectedLines = linesOf(expected);
    INFO(file << ": " << actualLines.size() << " lines computed, " << expectedLines.size()
              << " in the golden");
    auto reported = 0;
    for (auto const index:
         std::views::iota(std::size_t { 0 }, std::min(actualLines.size(), expectedLines.size())))
    {
        if (actualLines[index] == expectedLines[index] || reported == 8)
            continue;
        ++reported;
        UNSCOPED_INFO("computed " << actualLines[index] << "\ngolden   " << expectedLines[index]);
    }
    CHECK(actual == expected);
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

/// Whether this run writes the goldens rather than checking them (ISOLINE_WRITE_CROSSHOST_GOLDEN=1).
[[nodiscard]] bool writesGoldens()
{
    return core::LiveEnvironment {}.get("ISOLINE_WRITE_CROSSHOST_GOLDEN")
           == std::optional<std::string> { "1" };
}

} // namespace

TEST_CASE("CrossHost.arm64CodeIsIdenticalOnEveryHost")
{
    auto const binaries = specBinaries();
    REQUIRE(binaries.size() > 1'000);
    for (auto const& row: rowsOfThisEntry())
    {
        auto const text = goldenTextOf(binaries, row.abi);
        if (writesGoldens())
        {
            auto file = std::ofstream { goldenPathOf(row), std::ios::binary };
            file << text;
            REQUIRE(file.good());
            continue;
        }
        requireGolden(text, readText(goldenPathOf(row)), row.file);
    }
}

TEST_CASE("CrossHost.abiRowsDiffer")
{
    // arm64's code differs between OS ABIs only by their hardening rows (BTI pads, PAC signing): two ABIs of
    // the same row have the same goldens, and two of different rows differ in every function's code (the
    // entry's pad, the signed return).
    auto const binaries = specBinaries();
    for (auto const& left: GoldenRows)
        for (auto const& right: GoldenRows)
        {
            if (left.abi >= right.abi)
                continue;
            INFO(left.file << " against " << right.file);
            auto const& leftRow = isoline::compiler::arm64::hardeningFor(left.abi);
            auto const& rightRow = isoline::compiler::arm64::hardeningFor(right.abi);
            auto const sameRow = leftRow.pads == rightRow.pads && leftRow.signing == rightRow.signing;
            auto const leftText = readText(goldenPathOf(left));
            auto const rightText = readText(goldenPathOf(right));
            REQUIRE_FALSE(leftText.empty());
            CHECK((leftText == rightText) == sameRow);
            // The goldens' claim, computed here: on a binary that compiles, the rows decide equality.
            auto const compiles = std::ranges::find_if(binaries, [&](SpecBinary const& binary) {
                auto const line = digestLineOf(binary.bytes, left.abi);
                return line.has_value() && !line->starts_with("refused");
            });
            REQUIRE(compiles != binaries.end());
            CHECK((digestLineOf(compiles->bytes, left.abi) == digestLineOf(compiles->bytes, right.abi))
                  == sameRow);
        }
    // Linux's row signs and pads, Apple's does neither.
    CHECK(readText(goldenPathOf(GoldenRows[0])) != readText(goldenPathOf(GoldenRows[1])));
}

TEST_CASE("CrossHost.compilingUnderAHostileFloatEnvironment")
{
    // The compiler's own floats (spill weights, cost estimates) must not take the host's rounding mode or
    // flush-to-zero: compiled under FE_UPWARD with subnormals flushed and the alternate behaviours on, every
    // sixteenth binary's lines equal the golden's.
    constexpr auto Stride = std::size_t { 16 };
    auto const binaries = specBinaries();
    auto sampled = std::vector<SpecBinary> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, binaries.size()))
        if (index % Stride == 0)
            sampled.push_back(binaries[index]);
    for (auto const& row: GoldenRows)
    {
        auto golden = std::vector<std::string_view> {};
        auto const goldenText = readText(goldenPathOf(row));
        auto const lines = linesOf(goldenText);
        for (auto const& binary: sampled)
        {
            auto const line = std::ranges::find_if(lines, [&](std::string_view text) {
                return text.ends_with(std::format("  {}", binary.name));
            });
            if (line != lines.end())
                golden.push_back(*line);
        }
        auto expected = std::string {};
        for (auto const line: golden)
            std::format_to(std::back_inserter(expected), "{}\n", line);
        auto const hold = isoline::runtime::testing::HostFloatEnvironment {};
        isoline::runtime::testing::departFromIeeeDefaults();
        REQUIRE(std::fegetround() == FE_UPWARD);
        requireGolden(goldenTextOf(sampled, row.abi), expected, row.file);
    }
}

TEST_CASE("CrossHost.everyGoldenHasAnEntry")
{
    // CMake's isolineCrossHostRows (ISOLINE_CROSSHOST_ENTRIES, the row names joined by commas) gives every
    // golden a ctest entry of its own: a row added here without one would never be checked.
    auto const entries = core::LiveEnvironment {}.get("ISOLINE_CROSSHOST_ENTRIES");
    if (!entries)
        SKIP("not run by ctest");
    auto expected = std::string {};
    for (auto const& row: GoldenRows)
    {
        auto name = row.file;
        name.remove_prefix(std::string_view { "arm64-" }.size());
        name.remove_suffix(std::string_view { ".sha256" }.size());
        std::format_to(std::back_inserter(expected), "{}{}", expected.empty() ? "" : ",", name);
    }
    CHECK(*entries == expected);
}
