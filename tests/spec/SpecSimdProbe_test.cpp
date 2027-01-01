// SPDX-License-Identifier: Apache-2.0
// The spec suite's SIMD and relaxed SIMD files on x86-64 compiled code with the CPU feature probe masked
// (P5b Decision D10, Task 23): every core/simd and core/relaxed-simd file of the wasm3 suite, in both modes,
// with the code compiled for {SSE2} and for {SSE4.1} (with the SSSE3 below it), each module through a
// compiled engine row whose code is made at the masked tier. Where the host runs no x86-64 code it is
// skipped.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <memory>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "Oracle.hpp"
#include "ScriptRunner.hpp"
#include "SpecEngine.hpp"
#include "WastReader.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::compiler::x86_64::SimdTierTable;
using isoline::runtime::ExecutionMode;

namespace
{

/// The tiers the probe is masked to (D10): SSE2, and SSE4.1 with the tiers below it.
constexpr auto MaskedTiers = std::to_array<std::size_t>({ 0, 2 });

/// The code of @p module for the compiled engine with the probe masked to SimdTierTable row @p Tier: compiled
/// for x86-64 at its features, then sealed.
template <std::size_t Tier>
[[nodiscard]] isoline::api::engines::CodeOutcome maskedCode(
    isoline::validate::ValidatedModule const& module,
    std::span<isoline::runtime::ContextSlotImport const> contextSlots,
    isoline::api::EngineConfig const& config,
    isoline::api::EngineIdentity const& /*identity*/,
    isoline::compiler::CompileCancellation const& /*cancel*/)
{
    auto const compile = isoline::execution::testing::configFor(
        isoline::compiler::machine::Architecture::X64, config.mode, SimdTierTable[Tier].features);
    auto const lowered = isoline::compiler::moduleFeatures(isoline::compiler::machine::Architecture::X64);
    auto code = isoline::execution::testing::compileModule(
        module, compile, nullptr, nullptr, {}, lowered, contextSlots);
    if (!code)
        return std::unexpected { isoline::api::engines::loadErrorOf(code.error()) };
    return std::shared_ptr<isoline::runtime::ModuleCode const> { std::move(*code) };
}

/// The compiled engine's row with its code made by maskedCode() at SimdTierTable row @p Tier, SIMD and
/// relaxed SIMD runnable.
template <std::size_t Tier>
[[nodiscard]] isoline::api::engines::EngineRow const& maskedRow()
{
    static auto const row = [] {
        auto masked = *isoline::api::engines::rowOf(isoline::runtime::ExecutionEngine::Compiled);
        masked.unrunnable =
            masked.unrunnable.without(isoline::Feature::Simd).without(isoline::Feature::RelaxedSimd);
        masked.code = &maskedCode<Tier>;
        return masked;
    }();
    return row;
}

/// The masked row of SimdTierTable row @p tier (one of MaskedTiers).
[[nodiscard]] isoline::api::engines::EngineRow const& maskedRowOf(std::size_t tier)
{
    return tier == 0 ? maskedRow<0>() : maskedRow<2>();
}

/// The text of the file at @p path, read whole by its size: slurped through an istreambuf_iterator instead,
/// GCC 14's release build reports a potential null dereference of the stream buffer
/// (-Werror=null-dereference).
[[nodiscard]] std::string textOf(std::filesystem::path const& path)
{
    auto stream = std::ifstream { path, std::ios::binary };
    REQUIRE(stream.good());
    auto text = std::string(static_cast<std::size_t>(std::filesystem::file_size(path)), '\0');
    stream.read(text.data(), static_cast<std::streamsize>(text.size()));
    REQUIRE(stream.gcount() == static_cast<std::streamsize>(text.size()));
    return text;
}

/// Every .wast of the wasm3 suite's core/simd and core/relaxed-simd, in name order.
[[nodiscard]] std::vector<std::filesystem::path> simdScripts()
{
    auto scripts = std::vector<std::filesystem::path> {};
    for (auto const* directory: { "core/simd", "core/relaxed-simd" })
        for (auto const& entry: std::filesystem::directory_iterator {
                 std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests/spec/wasm3" / directory })
            if (entry.is_directory())
                scripts.push_back(entry.path() / (entry.path().filename().string() + ".wast"));
    std::ranges::sort(scripts);
    return scripts;
}

} // namespace

TEST_CASE("Spec.simdUnderAMaskedProbe")
{
    // Every file passes in both modes at both masked tiers: its commands' verdicts all Passed or the oracle's
    // Skipped, none Failed and no other Skipped (the commands of a module the compiler refuses). A failing
    // file is named with its counts and its first failure.
    if (!isoline::execution::testing::hostRuns(isoline::compiler::machine::Architecture::X64))
        SKIP("the code is x86-64's");
    auto const features = isoline::spectest::featuresNamed("wasm3");
    REQUIRE(features.has_value());
    auto const scripts = simdScripts();
    REQUIRE(scripts.size() > 50);
    auto failedFiles = std::vector<std::string> {};
    for (auto const tier: MaskedTiers)
        for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
            for (auto const& path: scripts)
            {
                auto const name =
                    std::format("{} at {} ({})",
                                path.stem().string(),
                                SimdTierTable[tier].name,
                                mode == ExecutionMode::Deterministic ? "deterministic" : "production");
                INFO(name);
                auto commands = isoline::spectest::parseWast(textOf(path), isoline::text::TextLimits {});
                REQUIRE(commands.has_value());
                auto oraclePath = path;
                oraclePath.replace_extension(".oracle");
                auto const oracle = isoline::spectest::parseOracle(textOf(oraclePath));
                REQUIRE(oracle.has_value());
                for (auto const& [ordinal, entry]: oracle->entries)
                    if (entry.skip)
                    {
                        commands->at(ordinal).kind = isoline::spectest::CommandKind::Skip;
                        commands->at(ordinal).text = *entry.skip;
                    }
                auto output = std::ostringstream {};
                auto observer = isoline::spectest::NoAgentObserver {};
                auto const engine = isoline::spectest::SpecEngine { .row = &maskedRowOf(tier), .mode = mode };
                auto const runner = isoline::spectest::ScriptRunner {
                    isoline::spectest::ScriptOptions { .features = *features, .engine = engine },
                    output,
                    observer
                };
                // On a thread of the stack the engine needs (EngineRow::threadStack()) and a MiB besides, as
                // isoline_spec_runner runs a script: Deterministic mode's grant is the wide rate's (P5b D5).
                auto const needed =
                    engine.row->threadStack(isoline::spectest::engineConfigOf(*features, engine, nullptr),
                                            isoline::runtime::StoreLimits {});
                auto verdicts = std::vector<isoline::spectest::Verdict> {};
                auto const ran = isoline::runtime::testing::runOnSmallStack(
                    static_cast<std::size_t>(needed + (uint64_t { 1 } << 20U)),
                    [&] { verdicts = runner.run(*commands, *oracle, path.string()); });
                REQUIRE(ran.has_value());
                auto const failed = std::ranges::count(verdicts, isoline::spectest::Verdict::Failed);
                auto const skipped = std::ranges::count(verdicts, isoline::spectest::Verdict::Skipped);
                auto const oracleSkips = std::ranges::count_if(
                    oracle->entries, [](auto const& entry) { return entry.second.skip.has_value(); });

                // A module the compiler refused would skip its commands: only the oracle's skips are
                // allowed.
                if (failed != 0 || skipped != oracleSkips)
                {
                    auto lines = std::istringstream { output.str() };
                    auto first = std::string {};
                    std::getline(lines, first);
                    failedFiles.push_back(std::format("{}: {} failed, {} skipped of {}; the first: {}",
                                                      name,
                                                      failed,
                                                      skipped,
                                                      verdicts.size(),
                                                      first));
                }
            }
    for (auto const& file: failedFiles)
        UNSCOPED_INFO(file);
    CHECK(failedFiles.empty());
}
