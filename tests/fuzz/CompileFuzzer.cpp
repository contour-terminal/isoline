// SPDX-License-Identifier: Apache-2.0
// isoline_compile_fuzzer: compiles each input's module for x86-64 or arm64, as bit 4 of its first byte asks,
// through the Compiler alone (FuzzTargets.hpp's runCompile()): a module the generator builds within the
// compiled engine's features, or the input's bytes through load, as its first byte asks. Traps when the
// compiler refuses a generated module or refuses a raw one with an error that is a compiler bug
// (RawCompileFindings); a crash, an assertion, a timeout or a compile past the RSS limit is one too, which
// -timeout and -rss_limit_mb set. Nothing is run, so it fuzzes on every host.
#include <cstddef>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include "FuzzTargets.hpp"
#include "FuzzerEntry.hpp"

namespace
{

std::expected<void, std::string> initialize(std::span<std::string_view const> /*rowFlags*/)
{
    return {};
}

std::expected<void, std::string> run(std::span<std::byte const> input)
{
    auto const verdict = isoline::fuzz::runCompile(input);
    if (!verdict)
        return std::unexpected { std::format("isoline_compile_fuzzer: COMPILE FINDING: {}\n"
                                             "isoline_compile_fuzzer: under libFuzzer, the \"Test unit "
                                             "written to\" line below names this input "
                                             "(docs/fuzzing.md, \"Triage\")\n",
                                             verdict.error()) };
    return {};
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::CompileFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Refused,
    .initialize = &initialize,
    .run = &run,
};
