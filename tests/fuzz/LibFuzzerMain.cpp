// SPDX-License-Identifier: Apache-2.0
// The entry points libFuzzer's main calls, in the clang-fuzz presets, for every fuzz target
// (FuzzerEntry.hpp).
//
// The command line: LLVMFuzzerInitialize() answers -h and --help with the target's usage, and refuses any
// other option libFuzzer would not read, before it reads the command line (screenLibFuzzerCommandLine()).
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <print>
#include <span>

#include "FuzzTools.hpp"
#include "FuzzerEntry.hpp"

extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    auto const& entry = isoline::fuzz::thisFuzzer;
    auto const arguments = isoline::fuzz::argumentsOf(*argc, *argv);
    if (auto const screened = isoline::fuzz::screenLibFuzzerCommandLine(entry.tool, arguments); !screened)
        std::exit(isoline::fuzz::reportEarlyExit(screened.error()));
    if (auto const ready = entry.initialize(); !ready)
    {
        std::println(stderr, "{}: {}", isoline::fuzz::fuzzToolRow(entry.tool).name, ready.error());
        std::exit(isoline::fuzz::ExitUsage);
    }
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, std::size_t size)
{
    if (auto const finding = isoline::fuzz::thisFuzzer.run(std::as_bytes(std::span { data, size })); !finding)
    {
        std::print(stderr, "{}", finding.error());
        __builtin_trap();
    }
    return 0;
}
