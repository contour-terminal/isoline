// SPDX-License-Identifier: Apache-2.0
// Cross-host determinism of arm64's code: the SHA-256 of the CompiledCode (compiler::testing::digestOf()) of
// every spec binary, compiled for arm64 under each OS ABI row in both execution modes, equals the golden
// tests/determinism/arm64-<row>.sha256 on every host that builds the compiler: x86-64 Linux (libstdc++),
// arm64 Linux, macOS (libc++) and Windows (MSVC STL), natively or under an emulator. The goldens were
// generated on x86-64. A difference is code that depends on the host it was compiled on: an order taken from
// pointers or a hash, a float the host's compiler contracted or rounded differently, the C++ library's
// unspecified choices (std::sort's order of equal elements). Regenerate the goldens, after a change that is
// meant to change arm64's code, with ISOLINE_WRITE_CROSSHOST_GOLDEN=1: it reports, per golden, how many lines
// changed their code and how many their metadata alone (compiler::testing::digestsOf()), so that a change
// meant to touch only metadata (P7's frames) is seen to leave the code alone.

#include <core/Environment.hpp>
#include <core/Sha256.hpp>
#include <core/platform/NativeFileSystem.hpp>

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
#include <functional>
#include <ios>
#include <iterator>
#include <map>
#include <memory_resource>
#include <optional>
#include <print>
#include <ranges>
#include <set>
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
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/WindowsUnwind.hpp>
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
    return core::platform::NativeFileSystem::instance().readFile(path).value_or(std::string {});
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

/// The digest line of @p bytes compiled for arm64 under @p abi: `<code> <metadata>`, the SHA-256 of its
/// CompiledCode's code digests and that of its metadata digests (compiler::testing::digestsOf()), each in
/// Modes' order, compiled for @p features, or `refused <code>` where the compiler refuses it (a deferred
/// feature); none for a binary that does not validate, which no row compiles.
[[nodiscard]] std::optional<std::string> digestLineOf(
    std::span<std::byte const> bytes,
    OperatingSystemAbi abi,
    isoline::FeatureSet features = isoline::compiler::compiledFeatures(),
    isoline::compiler::testing::ExceptionRecords records = isoline::compiler::testing::ExceptionRecords::Kept)
{
    auto const module = isoline::validate::ValidatedModule::load(
        bytes, isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    if (!module)
        return std::nullopt;
    auto codeHasher = core::Sha256 {};
    auto metadataHasher = core::Sha256 {};
    for (auto const mode: Modes)
    {
        auto const config = isoline::compiler::CompileConfig {
            isoline::compiler::machine::TargetDescription {
                .architecture = isoline::compiler::machine::Architecture::Arm64, .abi = abi, .features = {} },
            mode,
            isoline::compiler::SpectreGuard::Enabled,
            isoline::compiler::CompileLimits {},
            isoline::compiler::BoundsMode::Explicit,
            isoline::runtime::MemoryLayout {},
            isoline::compiler::ObserverPolls::Omitted,
            features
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
        auto const digests = isoline::compiler::testing::digestsOf(
            records == isoline::compiler::testing::ExceptionRecords::Stripped
                ? isoline::compiler::testing::withoutExceptionRecords(*compiled)
                : *compiled);
        codeHasher.update(digests.code);
        metadataHasher.update(digests.metadata);
    }
    return std::format("{} {}",
                       isoline::compiler::testing::hexOf(codeHasher.finish()),
                       isoline::compiler::testing::hexOf(metadataHasher.finish()));
}

/// The golden text of @p binaries under @p abi: one `<digest line>  <name>` line per binary that validates.
/// Each binary is compiled for @p features: compiledFeatures() for the goldens (the default).
[[nodiscard]] std::string goldenTextOf(
    std::span<SpecBinary const> binaries,
    OperatingSystemAbi abi,
    isoline::FeatureSet features = isoline::compiler::compiledFeatures(),
    isoline::compiler::testing::ExceptionRecords records = isoline::compiler::testing::ExceptionRecords::Kept)
{
    auto text = std::string {};
    for (auto const& binary: binaries)
        if (auto const line = digestLineOf(binary.bytes, abi, features, records))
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

/// How one binary's line differs between two goldens.
enum class LineChange : uint8_t
{
    None,     ///< Equal.
    Metadata, ///< Its metadata digest alone.
    Code,     ///< Its code digest alone.
    Both,     ///< Its code and its metadata digests.
    Refusal,  ///< A refusal on either side: refused or compiled, or refused for another reason.
    Added,    ///< In the newer golden only.
    Removed,  ///< In the older golden only.
};

/// What each LineChange is reported as, in its order.
constexpr auto LineChangeNames = std::to_array<std::string_view>({
    "unchanged",
    "metadata only",
    "code only",
    "code and metadata",
    "refusal",
    "added",
    "removed",
});
static_assert(LineChangeNames.size() == std::to_underlying(LineChange::Removed) + 1);

/// One golden line, split: `<code> <metadata>  <name>`, or `refused <code>  <name>`.
struct GoldenLine
{
    std::string_view code;     ///< The code digest, or `refused`.
    std::string_view metadata; ///< The metadata digest, or the refusal's code.
    std::string_view name;     ///< The binary's path under tests/spec.
};

/// @p line split into its parts; the name alone where it has no digests.
[[nodiscard]] GoldenLine goldenLineOf(std::string_view line)
{
    auto const nameAt = line.find("  ");
    if (nameAt == std::string_view::npos)
        return GoldenLine { .code = {}, .metadata = {}, .name = line };
    auto const digests = line.substr(0, nameAt);
    auto const space = digests.find(' ');
    return GoldenLine { .code = digests.substr(0, space),
                        .metadata =
                            space == std::string_view::npos ? std::string_view {} : digests.substr(space + 1),
                        .name = line.substr(nameAt + 2) };
}

/// How @p newer differs from @p older, two lines of the same binary.
[[nodiscard]] LineChange changeOf(GoldenLine const& older, GoldenLine const& newer)
{
    constexpr auto Refused = std::string_view { "refused" };
    if (older.code == Refused || newer.code == Refused)
        return older.code == newer.code && older.metadata == newer.metadata ? LineChange::None
                                                                            : LineChange::Refusal;
    auto const codeChanged = older.code != newer.code;
    auto const metadataChanged = older.metadata != newer.metadata;
    if (codeChanged)
        return metadataChanged ? LineChange::Both : LineChange::Code;
    return metadataChanged ? LineChange::Metadata : LineChange::None;
}

/// Per LineChange, how many binaries' lines changed so from @p older to @p newer, and the first few names.
struct GoldenChanges
{
    std::array<std::size_t, LineChangeNames.size()> counts {}; ///< Per LineChange, its lines.
    std::vector<std::string> examples;                         ///< The first changed lines, described.

    /// Whether any line changed.
    [[nodiscard]] bool empty() const noexcept
    {
        return std::ranges::all_of(counts | std::views::drop(1),
                                   [](std::size_t count) { return count == 0; });
    }

    /// The counts, one `<change>: <count>` per change that occurred.
    [[nodiscard]] std::string summary() const
    {
        auto text = std::string {};
        for (auto const index: std::views::iota(std::size_t { 1 }, counts.size()))
            if (counts[index] != 0)
                std::format_to(std::back_inserter(text),
                               "{}{}: {}",
                               text.empty() ? "" : ", ",
                               LineChangeNames[index],
                               counts[index]);
        return text.empty() ? std::string { "no line changed" } : text;
    }
};

/// How @p newer differs from @p older, binary by binary.
[[nodiscard]] GoldenChanges changesBetween(std::string_view older, std::string_view newer)
{
    constexpr auto Examples = std::size_t { 8 };
    auto changes = GoldenChanges {};
    auto const record =
        [&](LineChange change, std::string_view name, std::string_view was, std::string_view is) {
            ++changes.counts[std::to_underlying(change)];
            if (change != LineChange::None && changes.examples.size() < Examples)
                changes.examples.push_back(std::format("{} ({})\n  golden   {}\n  computed {}",
                                                       name,
                                                       LineChangeNames[std::to_underlying(change)],
                                                       was,
                                                       is));
        };
    auto const byName = [](std::string_view text) {
        auto lines = std::map<std::string_view, std::pair<GoldenLine, std::string_view>> {};
        for (auto const line: linesOf(text))
        {
            auto const parts = goldenLineOf(line);
            lines.emplace(parts.name, std::pair { parts, line });
        }
        return lines;
    };
    auto const olderLines = byName(older);
    auto const newerLines = byName(newer);
    auto names = std::set<std::string_view> {};
    for (auto const& lines: { std::cref(olderLines), std::cref(newerLines) })
        for (auto const& name: lines.get() | std::views::keys)
            names.insert(name);
    for (auto const name: names)
    {
        auto const olderLine = olderLines.find(name);
        auto const newerLine = newerLines.find(name);
        if (newerLine == newerLines.end())
            record(LineChange::Removed, name, olderLine->second.second, {});
        else if (olderLine == olderLines.end())
            record(LineChange::Added, name, {}, newerLine->second.second);
        else
            record(changeOf(olderLine->second.first, newerLine->second.first),
                   name,
                   olderLine->second.second,
                   newerLine->second.second);
    }
    return changes;
}

/// Checks @p actual against the golden @p expected, naming how many lines changed their code and how many
/// their metadata alone, and the first lines that differ.
void requireGolden(std::string_view actual, std::string_view expected, std::string_view file)
{
    auto const changes = changesBetween(expected, actual);
    INFO(file << ": " << changes.summary());
    for (auto const& example: changes.examples)
        UNSCOPED_INFO(example);
    CHECK(changes.empty());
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
            // The regeneration's report: what changed against the golden it replaces.
            auto const changes = changesBetween(readText(goldenPathOf(row)), text);
            std::println("{}: {}", row.file, changes.summary());
            for (auto const& example: changes.examples)
                std::println("{}", example);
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
    // arm64's code differs between OS ABIs only by their hardening rows (BTI pads, PAC signing) and their
    // unwind table formats (Windows' table follows the code): two ABIs of the same rows have the same
    // goldens, and two of different rows differ in every function's code (the entry's pad, the signed return)
    // or in the table after it.
    auto const binaries = specBinaries();
    for (auto const& left: GoldenRows)
        for (auto const& right: GoldenRows)
        {
            if (left.abi >= right.abi)
                continue;
            INFO(left.file << " against " << right.file);
            auto const& leftRow = isoline::compiler::arm64::hardeningFor(left.abi);
            auto const& rightRow = isoline::compiler::arm64::hardeningFor(right.abi);
            auto const unwindFormatOf = [](OperatingSystemAbi abi) {
                return isoline::compiler::unwindTableFormatOf(isoline::compiler::machine::TargetDescription {
                    .architecture = isoline::compiler::machine::Architecture::Arm64,
                    .abi = abi,
                    .features = {} });
            };
            auto const sameRow = leftRow.pads == rightRow.pads && leftRow.signing == rightRow.signing
                                 && unwindFormatOf(left.abi) == unwindFormatOf(right.abi);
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

TEST_CASE("CrossHost.regenerationReportsWhichPartChanged")
{
    // A regenerated golden reports per binary whether its code, its metadata or both changed, so that a
    // change meant to touch only metadata is seen to leave the code alone.
    constexpr auto Older = std::string_view { "c1 m1  a.wasm\n"
                                              "c2 m2  b.wasm\n"
                                              "c3 m3  c.wasm\n"
                                              "c4 m4  d.wasm\n"
                                              "refused 3  e.wasm\n"
                                              "c6 m6  f.wasm\n" };
    constexpr auto Newer = std::string_view { "c1 m1  a.wasm\n"
                                              "c2 mX  b.wasm\n"
                                              "cX m3  c.wasm\n"
                                              "cY mY  d.wasm\n"
                                              "c5 m5  e.wasm\n"
                                              "c7 m7  g.wasm\n" };
    auto const changes = changesBetween(Older, Newer);
    CHECK(changes.summary()
          == "metadata only: 1, code only: 1, code and metadata: 1, refusal: 1, added: 1, removed: 1");
    CHECK(changes.examples.size() == 6);
    CHECK(changesBetween(Older, Older).empty());
    CHECK(changesBetween(Older, Older).summary() == "no line changed");
}

TEST_CASE("Compiler.p5CorpusIsByteIdenticalAtAllOnArm64")
{
    // P5b Task 5: P5's whole codegen corpus, every spec binary, compiled for arm64 with every feature the
    // compiler's plans compile (plannedFeatures(): FeatureSet::all(), threads compiled since P21b, GC being
    // no Feature before P20), produces P5's exact bytes, the golden arm64-linux.sha256 that
    // compiledFeatures() produces. What a feature adds to code (the context slot of a cross-instance tail
    // call) is added only where a module uses it, never because the configuration names it. Exception
    // handling's site tables are the one exception (P5b Decisions D6, D15): keyed on the features, they come
    // with every call of compiled code, as records only, never code, so the corpus is compared with them
    // stripped (the code, every other record and the frames but their spill ranges); StackMaps.
    // noTablesWithoutExceptionHandling pins what they hold. Since arm64 lowers exception handling (P5b Task
    // 15), its code changes with the feature too, out of line: every stub that may unwind records the exit
    // frame and takes Resume (D17), a host path's CallHost among them, in every module of an engine with the
    // feature. So the feature is left out here, every other planned one kept, and the records kept, as the
    // golden has them for the modules that use the feature; Arm64Exceptions pins that code.
    auto const binaries = specBinaries();
    REQUIRE(binaries.size() > 1'000);
    STATIC_REQUIRE(isoline::compiler::plannedFeatures() == isoline::FeatureSet::all());
    auto const text =
        goldenTextOf(binaries,
                     OperatingSystemAbi::SystemV,
                     isoline::compiler::plannedFeatures().without(isoline::Feature::ExceptionHandling),
                     isoline::compiler::testing::ExceptionRecords::Kept);
    auto const golden = readText(sourceDirectory() / "tests" / "determinism" / "arm64-linux.sha256");
    REQUIRE_FALSE(golden.empty());
    CHECK(text == golden);
}
