// SPDX-License-Identifier: Apache-2.0
// isoline_text_fuzzer: compiles each input as the text format and gives what compiles to the load target
// (FuzzTargets.hpp's runText()); a lowering that breaks one of its published bounds is a finding. A reader
// that is not linear in its source shows as a timeout or past the RSS limit.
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
    auto const verdict = isoline::fuzz::runText(input);
    if (!verdict)
        return std::unexpected { std::format(
            "isoline_text_fuzzer: BOUND BROKEN: the lowering of the "
            "compiled text broke a published bound: {}\n"
            "isoline_text_fuzzer: under libFuzzer, the \"Test unit written to\" line below names this input "
            "(docs/fuzzing.md, \"Triage\")\n",
            verdict.error()) };
    return {};
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::TextFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Refused,
    .initialize = &initialize,
    .run = &run,
};
