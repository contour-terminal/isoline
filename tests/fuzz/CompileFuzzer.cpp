// SPDX-License-Identifier: Apache-2.0
// isoline_compile_fuzzer: compiles each input's module for x86-64 through the Compiler alone
// (FuzzTargets.hpp's runCompile()): a module the generator builds within the compiled engine's features, or
// the input's bytes through load, as its first byte asks. Traps when the compiler refuses a generated module
// or refuses a raw one with an error that is a compiler bug (RawCompileFindings); a crash, an assertion, a
// timeout or a compile past the RSS limit is one too, which -timeout and -rss_limit_mb set. Nothing is run,
// so it fuzzes on every host.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <print>
#include <span>

#include "FuzzTargets.hpp"

extern "C" int LLVMFuzzerInitialize(int* /*argc*/, char*** /*argv*/)
{
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, std::size_t size)
{
    auto const verdict = isoline::fuzz::runCompile(std::as_bytes(std::span { data, size }));
    if (!verdict)
    {
        std::println(stderr, "compile finding: {}", verdict.error());
        __builtin_trap();
    }
    return 0;
}
