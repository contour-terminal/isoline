// SPDX-License-Identifier: Apache-2.0
// isoline_disassembler_fuzzer: decodes each input with x86-64's disassembler from every offset, and dumps it
// as one function's assembly (FuzzTargets.hpp's runDisassembly()); traps when an instruction it reads lies
// past the bytes or has no text. A read past the input is AddressSanitizer's finding: the disassembler meets
// truncated and hostile bytes in a dump of any code, the data in it included.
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
    auto const verdict = isoline::fuzz::runDisassembly(std::as_bytes(std::span { data, size }));
    if (!verdict)
    {
        std::println(stderr, "rule broken: {}", verdict.error());
        __builtin_trap();
    }
    return 0;
}
