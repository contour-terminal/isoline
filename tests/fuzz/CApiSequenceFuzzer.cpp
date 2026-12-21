// SPDX-License-Identifier: Apache-2.0
// isoline_c_api_sequence_fuzzer: each input is a script of at most 256 calls of the C API (plan P17a, Task
// 18), one row of CApiOperationRows each, whose arguments the input's bytes choose among hostile ones: NULLs,
// handles of another store or of a deleted one, sizes that lie about the data behind them, nonzero reserved
// bytes, unknown option keys, and calls made from inside a host function on the store that runs it. Linked
// against isoline_c_static, so its fail handler is the one every check of the library calls: a precondition
// of the C++ code reached from C is a finding, as is a crash or a leak. A refusal, by error, NULL, false or
// trap, is not.
#include <core/Assert.hpp>

#include <cstddef>
#include <cstdio>
#include <expected>
#include <span>
#include <string>
#include <string_view>

#include "CApiOperationRows.hpp"
#include "FuzzTools.hpp"
#include "FuzzerEntry.hpp"

namespace
{

std::expected<void, std::string> initialize(std::span<std::string_view const> /*rowFlags*/)
{
    // A precondition reached from C is the finding: named here, before the process aborts.
    core::setFailHandler(
        [](std::string_view text, std::string_view message, std::string_view file, int line) {
            std::fprintf(stderr,
                         "isoline_c_api_sequence_fuzzer: PRECONDITION REACHED FROM C: %.*s %.*s (%.*s:%d)\n",
                         static_cast<int>(message.size()),
                         message.data(),
                         static_cast<int>(text.size()),
                         text.data(),
                         static_cast<int>(file.size()),
                         file.data(),
                         line);
        });
    return {};
}

std::expected<void, std::string> run(std::span<std::byte const> input)
{
    isoline::fuzz::capi::runScript(input);
    return {};
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::CApiSequenceFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Refused,
    .initialize = &initialize,
    .run = &run,
};
