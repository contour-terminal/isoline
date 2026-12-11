// SPDX-License-Identifier: Apache-2.0
// isoline_disassembler_fuzzer: decodes each input with x86-64's disassembler from every offset, and dumps it
// as one function's assembly (FuzzTargets.hpp's runDisassembly()); traps when an instruction it reads lies
// past the bytes or has no text. A read past the input is AddressSanitizer's finding: the disassembler meets
// truncated and hostile bytes in a dump of any code, the data in it included.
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
    auto const verdict = isoline::fuzz::runDisassembly(input);
    if (!verdict)
        return std::unexpected { std::format("isoline_disassembler_fuzzer: RULE BROKEN: {}\n"
                                             "isoline_disassembler_fuzzer: under libFuzzer, the \"Test unit "
                                             "written to\" line below names this input "
                                             "(docs/fuzzing.md, \"Triage\")\n",
                                             verdict.error()) };
    return {};
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::DisassemblerFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Refused,
    .initialize = &initialize,
    .run = &run,
};
