// SPDX-License-Identifier: Apache-2.0
// isoline_load_fuzzer: decodes and validates each input as a module, and lowers it within a small compile
// budget (FuzzTargets.hpp's runLoad()); a lowering that breaks one of its published bounds is a finding. A
// lowering that is not linear in its input shows as a timeout or past the RSS limit, which -timeout and
// -rss_limit_mb set.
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
    auto const verdict = isoline::fuzz::runLoad(input, isoline::fuzz::LoadCompileBudget);
    if (!verdict)
        return std::unexpected { std::format(
            "isoline_load_fuzzer: BOUND BROKEN: the lowering broke a published bound: {}\n"
            "isoline_load_fuzzer: under libFuzzer, the \"Test unit written to\" line below names this input "
            "(docs/fuzzing.md, \"Triage\")\n",
            verdict.error()) };
    return {};
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::LoadFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Refused,
    .initialize = &initialize,
    .run = &run,
};
