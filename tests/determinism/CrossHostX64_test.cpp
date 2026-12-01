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

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/testing/CodeDigest.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace
{

using isoline::compiler::machine::OperatingSystemAbi;
using isoline::runtime::ExecutionMode;

/// One golden: the OS ABI row x86-64's code is compiled under, and the file its digests are checked in as.
struct GoldenRow
{
    OperatingSystemAbi abi; ///< The row.
    std::string_view file;  ///< Its golden, under tests/determinism.
};

/// Every x86-64 OS ABI row, one golden each.
constexpr auto GoldenRows = std::to_array<GoldenRow>({
    { .abi = OperatingSystemAbi::SystemV, .file = "x64-systemv.sha256" },
    { .abi = OperatingSystemAbi::Windows, .file = "x64-windows.sha256" },
});

/// The modes each binary is compiled in, in the order their digests enter its line's.
constexpr auto Modes = std::to_array({ ExecutionMode::Production, ExecutionMode::Deterministic });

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
    auto const root = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "spec";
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

/// The digest line of @p bytes compiled for x86-64 under @p abi: the SHA-256 of its CompiledCode digests in
/// Modes' order, or `refused <code>` where the compiler refuses it (a deferred feature); none for a binary
/// that does not validate, which no row compiles.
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
                .architecture = isoline::compiler::machine::Architecture::X64, .abi = abi, .features = {} },
            mode
        };
        auto const target = isoline::compiler::x86_64::X64Target::create(config.target);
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
    auto const binaries = specBinaries();
    REQUIRE(binaries.size() > 1'000);
    auto const writes =
        core::LiveEnvironment {}.get("ISOLINE_WRITE_CROSSHOST_GOLDEN") == std::optional<std::string> { "1" };
    for (auto const& row: GoldenRows)
    {
        INFO(row.file);
        auto const path = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "determinism" / row.file;
        auto const text = goldenTextOf(binaries, row.abi);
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
