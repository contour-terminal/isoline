// SPDX-License-Identifier: Apache-2.0
//
// isoline_arm64_samples: prints the arm64 sequences Isoline carries encoded (the shadow-stack row's,
// compiler/machine/ShadowStackSamples.hpp) as `hex<TAB>text<TAB>row` lines, for scripts/check-encodings.py
// --architecture arm64-sequences. Exits 1, naming the sequence on stderr, if one has no lines.

#include <cstdio>
#include <print>

#include <isoline/compiler/machine/ShadowStackSamples.hpp>

int main()
{
    auto const lines = isoline::compiler::machine::shadowStackSampleLines();
    if (!lines)
    {
        std::println(stderr, "{}", lines.error());
        return 1;
    }
    for (auto const& line: *lines)
        std::println("{}", line);
    return 0;
}
