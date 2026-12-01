// SPDX-License-Identifier: Apache-2.0
// The entry point libFuzzer calls in a component fuzz target built under ISOLINE_FUZZING (the clang-fuzz
// presets): it runs the target (ComponentFuzzTargets.hpp) on each input, and at a finding prints it and
// aborts, which libFuzzer reports as a crash and saves the input of ("Test unit written to").
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <print>
#include <span>

#include "ComponentFuzzTargets.hpp"

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, std::size_t size);

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, std::size_t size)
{
    auto const& target = isoline::fuzz::component::thisTarget;
    auto const input = std::as_bytes(std::span { data, size });
    if (auto const finding = target.run(input); !finding)
    {
        std::println(stderr, "{}: FINDING: {}", target.name, finding.error());
        std::abort();
    }
    return 0;
}
