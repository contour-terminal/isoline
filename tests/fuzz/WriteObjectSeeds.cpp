// SPDX-License-Identifier: Apache-2.0
// isoline-object-seeds <directory>: writes the object fuzz target's interim seeds (ObjectFuzzTargets.hpp's
// objectSeeds()) into <directory>, created when missing. tests/fuzz/make-object-corpus.py runs it.
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <print>
#include <span>

#include "ObjectFuzzTargets.hpp"

int main(int argc, char* argv[])
{
    if (argc != 2)
    {
        std::println(stderr, "usage: isoline-object-seeds <directory>");
        return 2;
    }
    auto const directory = std::filesystem::path { argv[1] };
    std::filesystem::create_directories(directory);
    auto const seeds = isoline::fuzz::objects::objectSeeds(isoline::fuzz::objects::makeObjectFixture());
    for (auto const& seed: seeds)
    {
        auto file = std::ofstream { directory / seed.name, std::ios::binary };
        file.write(reinterpret_cast<char const*>(seed.bytes.data()),
                   static_cast<std::streamsize>(seed.bytes.size()));
        if (!file)
        {
            std::println(stderr, "isoline-object-seeds: cannot write '{}'", (directory / seed.name).string());
            return 1;
        }
    }
    std::println("isoline-object-seeds: {} seeds written to {}", seeds.size(), directory.string());
    return 0;
}
