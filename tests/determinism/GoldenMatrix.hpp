// SPDX-License-Identifier: Apache-2.0
// What both cross-host golden tests share (CrossHostX64_test.cpp, CrossHost_test.cpp): the corpus they
// compile, and the configuration a golden row compiles it under. A row is an OS ABI and a configuration: the
// CPU features the code is selected for, how memory accesses are bounds-checked, the Spectre guard and the
// observer polls
// (#534). The rows of the quick lane are the OS ABI rows of the baseline configuration; the matrix rows hold
// the configuration fixed per row and vary it, so that a lowering of any CPU tier or bounds layout is in some
// golden.
#pragma once

#include <core/Environment.hpp>
#include <core/Utils.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/Validator.hpp>

namespace isoline::goldens
{

/// How a golden's memory accesses are bounds-checked: explicitly, or by the guard pages of a published
/// layout, as isoline-benchmark's --bounds rows do (benchmarks/GuestRun.hpp's BoundsTable).
enum class GoldenBounds : uint8_t
{
    Explicit,       ///< Every access checked by the code.
    WasmtimeParity, ///< Guard pages of runtime::LayoutRow::WasmtimeParity: 4 GiB and a 32 MiB guard.
    Capped,         ///< Guard pages of runtime::LayoutRow::Capped, under CappedMemoryBytes.
};

/// Which ctest lane a golden runs in.
enum class GoldenLane : uint8_t
{
    Quick,  ///< Every pull request: the OS ABI rows of the baseline configuration.
    Matrix, ///< The full lane, and every pull request of #528 by its ctest label `goldens`.
};

/// The configuration a golden compiles its corpus under, beside its OS ABI.
struct GoldenConfig
{
    compiler::machine::CpuFeatures cpu {};        ///< The CPU features code is selected for.
    GoldenBounds bounds = GoldenBounds::Explicit; ///< How memory accesses are checked.
    compiler::SpectreGuard spectre =
        compiler::SpectreGuard::Enabled; ///< Whether checked addresses are clamped.
    compiler::ObserverPolls polls =
        compiler::ObserverPolls::Omitted; ///< Whether the observer polls are emitted.

    /// Whether both compile alike.
    [[nodiscard]] constexpr bool operator==(GoldenConfig const&) const noexcept = default;
};

/// The configuration of the quick lane's rows, and of every golden before #534: no CPU feature, explicit
/// bounds, the Spectre guard on, no observer polls.
inline constexpr auto BaselineConfig = GoldenConfig {};

/// The memory cap of a Capped golden: the benchmarks' guard-capped row's (benchmarks/GuestRun.hpp), 32 MiB,
/// below 4 GiB so that its code checks the index and leaves only the offset to the guard.
inline constexpr auto CappedMemoryBytes = uint64_t { 32 } << 20;

/// The page size a guard-page golden's layout is rounded to. CappedMemoryBytes is a whole number of pages of
/// every host's size, so the layout, and with it the code, is the same on each.
inline constexpr auto GoldenPageSize = uint64_t { 4096 };

/// Every CPU feature that extends @p architecture: the reference machine's, which reports them all (Zen 5 on
/// x86-64).
/// @param architecture The instruction set.
/// @return Its features.
[[nodiscard]] constexpr compiler::machine::CpuFeatures everyFeatureOf(
    compiler::machine::Architecture architecture)
{
    auto features = compiler::machine::CpuFeatures {};
    for (auto const& row: compiler::machine::CpuFeatureTable)
        if (row.architecture == architecture)
            features = features.with(row.feature);
    return features;
}

/// The configuration @p golden compiles under for @p architecture and @p abi in @p mode, for the WebAssembly
/// @p features.
/// @param architecture The target's instruction set.
/// @param abi The target's OS ABI.
/// @param mode The execution mode.
/// @param golden The golden's configuration.
/// @param features The WebAssembly features compiled.
/// @return The configuration.
[[nodiscard]] inline compiler::CompileConfig compileConfigOf(compiler::machine::Architecture architecture,
                                                             compiler::machine::OperatingSystemAbi abi,
                                                             runtime::ExecutionMode mode,
                                                             GoldenConfig const& golden,
                                                             FeatureSet features)
{
    auto const guarded = golden.bounds != GoldenBounds::Explicit;
    auto const layout = [&] {
        switch (golden.bounds)
        {
            case GoldenBounds::Explicit: return runtime::MemoryLayout {};
            case GoldenBounds::WasmtimeParity:
                return runtime::layoutOf(
                    runtime::LayoutRow::WasmtimeParity, CappedMemoryBytes, GoldenPageSize);
            case GoldenBounds::Capped:
                return runtime::layoutOf(runtime::LayoutRow::Capped, CappedMemoryBytes, GoldenPageSize);
        }
        std::unreachable();
    }();
    return compiler::CompileConfig { compiler::machine::TargetDescription {
                                         .architecture = architecture, .abi = abi, .features = golden.cpu },
                                     mode,
                                     golden.spectre,
                                     compiler::CompileLimits {},
                                     guarded ? compiler::BoundsMode::GuardPages
                                             : compiler::BoundsMode::Explicit,
                                     layout,
                                     golden.polls,
                                     features };
}

/// @p bytes decoded and validated with every proposal, none refused as unrunnable: as an engine that runs
/// them all validates, so that the corpus's threads and GC modules are compiled too
/// (validate::UnrunnableProposals refuses them by default, which left the goldens before #534 without a
/// shared memory or an atomic).
/// @param bytes The module's bytes.
/// @return The module, or why it does not validate.
[[nodiscard]] inline auto loadForGolden(std::span<std::byte const> bytes)
{
    return validate::ValidatedModule::load(bytes,
                                           FeatureSet::all(),
                                           binary::DecodeLimits {},
                                           validate::BodyOrder::InSectionOrder,
                                           FeatureSet::none());
}

/// The text of @p path, read whole; empty where it cannot be read.
[[nodiscard]] inline std::string readText(std::filesystem::path const& path)
{
    return core::platform::NativeFileSystem::instance().readFile(path).value_or(std::string {});
}

/// One binary of the corpus: its name, as its golden line names it, and its bytes.
struct CorpusBinary
{
    std::string name; ///< Its path under tests/spec, or under the source tree for a benchmark guest.
    std::vector<std::byte> bytes; ///< Its bytes.
};

/// The `.wasm` files under @p directory, in name order, each named by its path relative to @p namedFrom.
[[nodiscard]] inline std::vector<CorpusBinary> binariesUnder(std::filesystem::path const& directory,
                                                             std::filesystem::path const& namedFrom)
{
    auto binaries = std::vector<CorpusBinary> {};
    for (auto const& entry: std::filesystem::recursive_directory_iterator { directory })
    {
        if (!entry.is_regular_file() || entry.path().extension() != ".wasm")
            continue;
        auto const text = readText(entry.path());
        auto bytes = std::vector<std::byte>(text.size());
        std::ranges::transform(text, bytes.begin(), [](char const c) { return static_cast<std::byte>(c); });
        binaries.push_back(CorpusBinary { .name = entry.path().lexically_relative(namedFrom).generic_string(),
                                          .bytes = std::move(bytes) });
    }
    std::ranges::sort(binaries, {}, &CorpusBinary::name);
    return binaries;
}

/// Every committed spec binary in name order (named under tests/spec), then every benchmark guest in name
/// order (named under the source tree, `benchmarks/guests/<name>.wasm`): the guests are what the comparisons
/// against Wasmtime run, so their code is held to the goldens too.
/// @param sourceDirectory The source tree's root.
/// @return The corpus.
[[nodiscard]] inline std::vector<CorpusBinary> corpusBinaries(std::filesystem::path const& sourceDirectory)
{
    auto binaries = binariesUnder(sourceDirectory / "tests" / "spec", sourceDirectory / "tests" / "spec");
    auto guests = binariesUnder(sourceDirectory / "benchmarks" / "guests", sourceDirectory);
    std::ranges::move(guests, std::back_inserter(binaries));
    return binaries;
}

/// One of the equal parts a ctest entry takes the corpus in, so that no entry compiles all of it within one
/// time limit: every count-th binary, from the index-th on.
struct CorpusPart
{
    std::size_t index = 0; ///< Which part, below count.
    std::size_t count = 1; ///< How many there are; 1 is the whole corpus.
};

/// The part @p text spells as `<index>/<count>`.
/// @return It; or nothing where the text is no part.
[[nodiscard]] inline std::optional<CorpusPart> parseCorpusPart(std::string_view text)
{
    auto const slash = text.find('/');
    if (slash == std::string_view::npos)
        return std::nullopt;
    auto const index = core::toInteger<10, std::size_t>(text.substr(0, slash));
    auto const count = core::toInteger<10, std::size_t>(text.substr(slash + 1));
    if (!index || !count || *index >= *count)
        return std::nullopt;
    return CorpusPart { .index = *index, .count = *count };
}

/// The part this process was given in ISOLINE_CROSSHOST_PART: the whole corpus where it is not set.
/// @return It; or nothing where the variable holds no part.
[[nodiscard]] inline std::optional<CorpusPart> givenCorpusPart()
{
    auto const text = core::LiveEnvironment {}.get("ISOLINE_CROSSHOST_PART");
    return text ? parseCorpusPart(*text) : CorpusPart {};
}

/// The binaries of @p part, in @p binaries' order.
[[nodiscard]] inline std::vector<CorpusBinary> partOf(std::vector<CorpusBinary> binaries, CorpusPart part)
{
    auto taken = std::vector<CorpusBinary> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, binaries.size()))
        if (index % part.count == part.index)
            taken.push_back(std::move(binaries[index]));
    return taken;
}

/// The name of the binary @p line of a golden is about: digests or a refusal, two spaces, the name.
/// @return It; empty where the line names none.
[[nodiscard]] inline std::string_view nameInGoldenLine(std::string_view line)
{
    constexpr auto Separator = std::string_view { "  " };
    auto const separator = line.rfind(Separator);
    return separator == std::string_view::npos ? std::string_view {}
                                               : line.substr(separator + Separator.size());
}

/// The first line of @p golden that no part would compare as the whole text does: one that names no binary of
/// @p corpus, or one out of the corpus' order. A binary may have no line.
/// @return It; or nothing where there is none.
[[nodiscard]] inline std::optional<std::string> strayGoldenLine(std::string_view golden,
                                                                std::span<CorpusBinary const> corpus)
{
    for (auto const range: std::views::split(golden, '\n'))
    {
        auto const line = std::string_view { range.begin(), range.end() };
        if (line.empty())
            continue;
        auto const named = std::ranges::find(corpus, nameInGoldenLine(line), &CorpusBinary::name);
        if (named == corpus.end())
            return std::string { line };
        corpus = corpus.subspan(static_cast<std::size_t>(named - corpus.begin()) + 1);
    }
    return std::nullopt;
}

/// The lines of @p golden that name one of @p binaries, in the golden's order.
[[nodiscard]] inline std::string goldenLinesOf(std::string_view golden,
                                               std::span<CorpusBinary const> binaries)
{
    auto names = std::set<std::string_view> {};
    for (auto const& binary: binaries)
        names.insert(binary.name);
    auto lines = std::string {};
    for (auto const range: std::views::split(golden, '\n'))
    {
        auto const line = std::string_view { range.begin(), range.end() };
        if (names.contains(nameInGoldenLine(line)))
            lines.append(line).push_back('\n');
    }
    return lines;
}

} // namespace isoline::goldens
